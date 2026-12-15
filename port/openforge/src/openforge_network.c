/*
 * OpenForge Standalone Studio ("OpenForge.exe")
 * Collaborative P2P Forge Network Synchronization:
 * - Bidirectional Spawn (!FS: / !FH:), Transform (!FM:), Delete (!FD:) and Firefight marker usage (!FU:) replication
 * - AI spawn settings (!FA:) and GOAL (!FJ:), a placed scenery's SCALE (!FZ:), a volume's settings (!FW:),
 *   an emitter's DEAL DAMAGE (!FN:), a scenery's COLLISION (!FK:)
 * - Per-Player Monitor vs. Spartan mode & 3D Monitor flight state synchronization (!FT:)
 * - Late-join / full-session state synchronization (!FQ)
 * - Automatic client-side external tag & .ocetags faulting on object creation
 * Strictly modular inside FORGE CODE/ with zero modifications to source/ or port/.
 */

#include "cseries.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "game/game.h"
#include "game/players.h"
#include "objects/objects.h"
#include "units/units.h"
#include "units/unit_definitions.h"
#include "items/items.h"
#include "scenario/scenario_definitions.h"
#include "tag_files/tag_groups.h"
#include "network_distributed.h"
#include "network_chat.h"

#include "openforge_engine.h"
#include "openforge_env_studio.h"
#include "openforge_map_settings.h"
#include "openforge_version.h"
#include "openforge_volumes.h"

/* (an AI spawn's settings and GOAL as packets: below) */
static int forge_ai_spawn_packet(int32_t live_idx, char *msg, size_t msg_size);
static int forge_ai_goal_packet(int32_t live_idx, char *msg, size_t msg_size);
static void forge_broadcast_packet_to_clients(char const *text, long exclude_machine_index);
static void forge_send_packet_to_host(char const *text);
static void forge_send_packet_to_machine(long machine_index, char const *text);

extern unsigned long system_milliseconds(void);
extern void orig_network_objects_handle_changes(void const *entries, short count);
extern void *cache_files_tag_instances(long *count);

struct forge_net_tag_instance
{
	long group_tag;
	long parent_group_tags[2];
	long tag_index;
	char *name;
	void *base_address;
	unsigned long unused[2];
};

struct forge_packet
{
	struct distributed_message_header header;
	struct distributed_forge_message msg;
};

struct forge_distributed_object_change
{
	byte change;
	byte flags;
	byte owner_player_index;
	byte forced_shader_permutation_index;
	long object_index;
	long definition_index;
	short owner_team_index;
	short variant_number;
	real_point3d position;
	real_vector3d forward;
	real_vector3d up;
	real_vector3d translational_velocity;
	real_vector3d angular_velocity;
	real_rgb_color change_colors[4];
	byte region_permutations[8];
};

/* (by the engine's object index: every object the map can hold,
HALO_PORT_MAXIMUM_OBJECTS_PER_MAP. A map with many of its own puts placed
objects past 2048, which were not kept in step) */
#define FORGE_MAX_TRACKED_NET_OBJECTS 8192
#define FORGE_MAX_CLIENT_MACHINES     32

static unsigned long g_last_transform_send_ms = 0;
static unsigned long g_last_monitor_send_ms = 0;
static float g_last_monitor_sent_x = 0.0f;
static float g_last_monitor_sent_y = 0.0f;
static float g_last_monitor_sent_z = 0.0f;
static float g_last_monitor_sent_yaw = 0.0f;
static float g_last_monitor_sent_pitch = 0.0f;
static int g_client_requested_full_sync = 0;
static unsigned long g_client_join_ms = 0;

/* Maps absolute object index -> resolved local tag definition_index & Forge live_idx */
/* (about 1 MB: on the heap, FORGE_HEAP_STATIC, which the Android image has
no room for) */
struct forge_net_objects
{
	long def_index[FORGE_MAX_TRACKED_NET_OBJECTS];
	int32_t live_index[FORGE_MAX_TRACKED_NET_OBJECTS];
	uint8_t is_held[FORGE_MAX_TRACKED_NET_OBJECTS];
	uint8_t has_deferred_create[FORGE_MAX_TRACKED_NET_OBJECTS];
	struct forge_distributed_object_change deferred_create[FORGE_MAX_TRACKED_NET_OBJECTS];
};
FORGE_HEAP_STATIC(struct forge_net_objects, s_net_objects)
#define g_net_obj_def_index (FORGE_HEAP(s_net_objects).def_index)
#define g_net_obj_live_index (FORGE_HEAP(s_net_objects).live_index)
#define g_net_obj_is_held (FORGE_HEAP(s_net_objects).is_held)
#define g_net_obj_has_deferred_create (FORGE_HEAP(s_net_objects).has_deferred_create)
#define g_net_obj_deferred_create (FORGE_HEAP(s_net_objects).deferred_create)
static uint8_t g_suppressed_change_slots[256];

/* Host per-machine incremental full-sync cursor (-1 = idle, >= 0 = next live_idx to send) */
static int g_host_machine_known[FORGE_MAX_CLIENT_MACHINES];
static int g_host_machine_sync_cursor[FORGE_MAX_CLIENT_MACHINES];
static int g_host_machine_mon_synced[FORGE_MAX_CLIENT_MACHINES];
static unsigned long g_host_machine_last_fq_ms[FORGE_MAX_CLIENT_MACHINES];
static unsigned long g_host_machine_fs_window_ms[FORGE_MAX_CLIENT_MACHINES];
static int g_host_machine_fs_count[FORGE_MAX_CLIENT_MACHINES];

/* Co-Op Permissions & Authoritative Session Enforcement */
static uint8_t s_machine_perm[FORGE_MAX_CLIENT_MACHINES];
static int s_host_only_delete_bake = 0;
static unsigned long s_host_last_nack_ms[FORGE_MAX_CLIENT_MACHINES];
static unsigned long s_host_last_lease_sweep_ms = 0;
static unsigned long s_client_last_grab_heartbeat_ms = 0;
static int32_t s_client_last_grab_live_idx = -1;

enum forge_net_rate_kind
{
	FORGE_RATE_TRANSFORM = 0,
	FORGE_RATE_MUTATION  = 1,
	FORGE_RATE_SYNC_REQ  = 2
};

struct forge_machine_rate_bucket
{
	uint32_t transform_last_ms;
	float transform_tokens;
	uint32_t mutation_last_ms;
	float mutation_tokens;
	uint32_t last_sync_req_ms;
	uint8_t initialized;
	uint8_t has_sync_req;
	uint8_t pad_rb[2];
};

static struct forge_machine_rate_bucket g_host_machine_rates[FORGE_MAX_CLIENT_MACHINES];

static int forge_net_coords_valid(float x, float y, float z, int yaw_cr, int pitch_cr, int roll_cr)
{
	if (!(x == x && y == y && z == z))
		return 0;
	if (x < -50000.0f || x > 50000.0f ||
		y < -50000.0f || y > 50000.0f ||
		z < -50000.0f || z > 50000.0f)
		return 0;
	if (yaw_cr < -100000 || yaw_cr > 100000 ||
		pitch_cr < -100000 || pitch_cr > 100000 ||
		roll_cr < -100000 || roll_cr > 100000)
		return 0;
	return 1;
}

static void forge_format_props_packet(
	char *out_buf,
	size_t out_sz,
	int32_t live_idx,
	struct forge_live_instance const *inst)
{
	snprintf(
		out_buf,
		out_sz,
		"!FXP:%X:%d:%X:%u:%d:%u",
		(unsigned int)live_idx,
		(int)inst->team_designator,
		(unsigned int)inst->gametype_flags,
		(unsigned int)inst->physics_mode,
		(int)inst->respawn_timer_sec,
		(unsigned int)inst->group_id);
}

static void forge_net_apply_linked_physics_flags(
	unsigned long *io_flags,
	uint8_t physics_mode,
	int is_held,
	int no_collision)
{
	int is_phased;

	if (!io_flags)
		return;
	is_phased = (physics_mode == _forge_physics_phased) ? 1 : 0;
	SET_FLAG(*io_flags, _object_no_collisions_bit, (is_held || is_phased || no_collision) ? TRUE : FALSE);
	SET_FLAG(*io_flags, _object_forge_phased_bit, is_phased ? TRUE : FALSE);
}

static int forge_net_client_edit_allowed(int machine_perm, int host_only_delete_bake, char const *text)
{
	if (!text || text[0] != '!' || text[1] != 'F')
		return 0;
	if (strncmp(text, "!FT:", 4) == 0 || strcmp(text, "!FQ") == 0 || strncmp(text, "!FP:", 4) == 0)
		return 1;
	if (machine_perm == OF_PERM_VIEW_ONLY)
		return 0;
	if (strncmp(text, "!FD:", 4) == 0 || strncmp(text, "!FL:", 4) == 0)
	{
		if (host_only_delete_bake || machine_perm != OF_PERM_FULL)
			return 0;
	}
	return 1;
}

static int forge_net_packet_rate_kind(char const *text)
{
	if (!text || text[0] != '!' || text[1] != 'F')
		return -1;
	if (strncmp(text, "!FT:", 4) == 0 || strncmp(text, "!FP:", 4) == 0)
		return -1;
	if (strncmp(text, "!FM:", 4) == 0)
		return FORGE_RATE_TRANSFORM;
	if (strncmp(text, "!FQ", 3) == 0)
		return FORGE_RATE_SYNC_REQ;
	if (strncmp(text, "!FS:", 4) == 0 ||
		strncmp(text, "!FD:", 4) == 0 ||
		strncmp(text, "!FXP:", 5) == 0 ||
		strncmp(text, "!FL:", 4) == 0 ||
		strncmp(text, "!FG:", 4) == 0 ||
		strncmp(text, "!FZ:", 4) == 0 ||
		strncmp(text, "!FU:", 4) == 0 ||
		strncmp(text, "!FV:", 4) == 0 ||
		strncmp(text, "!FN:", 4) == 0 ||
		strncmp(text, "!FK:", 4) == 0 ||
		strncmp(text, "!FC:", 4) == 0 ||
		strncmp(text, "!FW:", 4) == 0 ||
		strncmp(text, "!FA:", 4) == 0 ||
		strncmp(text, "!FJ:", 4) == 0)
		return FORGE_RATE_MUTATION;
	return -1;
}

static int forge_net_rate_limit_allow(
	struct forge_machine_rate_bucket *b,
	uint32_t now_ms,
	int kind)
{
	float dt_ms;

	if (!b || kind < 0)
		return 1;

	if (!b->initialized)
	{
		b->initialized = 1;
		b->transform_last_ms = now_ms;
		b->transform_tokens = 45.0f;
		b->mutation_last_ms = now_ms;
		b->mutation_tokens = 20.0f;
		b->has_sync_req = 0;
	}

	switch (kind)
	{
		case FORGE_RATE_TRANSFORM:
			dt_ms = (float)(uint32_t)(now_ms - b->transform_last_ms);
			b->transform_last_ms = now_ms;
			b->transform_tokens += dt_ms * 0.035f;
			if (b->transform_tokens > 45.0f)
				b->transform_tokens = 45.0f;
			if (b->transform_tokens < 1.0f)
				return 0;
			b->transform_tokens -= 1.0f;
			return 1;

		case FORGE_RATE_MUTATION:
			dt_ms = (float)(uint32_t)(now_ms - b->mutation_last_ms);
			b->mutation_last_ms = now_ms;
			b->mutation_tokens += dt_ms * 0.012f;
			if (b->mutation_tokens > 20.0f)
				b->mutation_tokens = 20.0f;
			if (b->mutation_tokens < 1.0f)
				return 0;
			b->mutation_tokens -= 1.0f;
			return 1;

		case FORGE_RATE_SYNC_REQ:
			if (b->has_sync_req && (uint32_t)(now_ms - b->last_sync_req_ms) < 2000u)
				return 0;
			b->has_sync_req = 1;
			b->last_sync_req_ms = now_ms;
			return 1;

		default:
			return 1;
	}
}

int openforge_net_get_machine_perm(int machine_index)
{
	if (machine_index < 0 || machine_index >= FORGE_MAX_CLIENT_MACHINES)
		return OF_PERM_VIEW_ONLY;
	return (int)s_machine_perm[machine_index];
}

void openforge_net_set_machine_perm(int machine_index, int perm)
{
	if (machine_index < 0 || machine_index >= FORGE_MAX_CLIENT_MACHINES)
		return;
	if (perm < OF_PERM_FULL || perm > OF_PERM_VIEW_ONLY)
		perm = OF_PERM_FULL;
	s_machine_perm[machine_index] = (uint8_t)perm;
	if (forge_is_multiplayer_session() && game_connection() == _game_connection_network_server)
	{
		char msg[64];
		snprintf(msg, sizeof(msg), "!FPR:%d:%d:%d", machine_index, perm, s_host_only_delete_bake ? 1 : 0);
		forge_broadcast_packet_to_clients(msg, -1);
	}
}

int openforge_net_host_only_delete_bake(void)
{
	return s_host_only_delete_bake;
}

void openforge_net_set_host_only_delete_bake(int host_only)
{
	s_host_only_delete_bake = host_only ? 1 : 0;
	if (forge_is_multiplayer_session() && game_connection() == _game_connection_network_server)
	{
		char msg[64];
		snprintf(msg, sizeof(msg), "!FPR:-1:0:%d", s_host_only_delete_bake ? 1 : 0);
		forge_broadcast_packet_to_clients(msg, -1);
	}
}

static int fn_machine_can_build(long machine_index)
{
	if (machine_index < 0 || machine_index >= FORGE_MAX_CLIENT_MACHINES)
		return 0;
	return s_machine_perm[machine_index] != OF_PERM_VIEW_ONLY;
}

static int fn_machine_can_delete_or_lock(long machine_index)
{
	if (s_host_only_delete_bake)
		return 0;
	if (machine_index < 0 || machine_index >= FORGE_MAX_CLIENT_MACHINES)
		return 0;
	return s_machine_perm[machine_index] == OF_PERM_FULL;
}

static int fn_finite_coord(float v)
{
	return (v == v) && (v >= -100000.0f && v <= 100000.0f);
}

static void fn_init_empty_live_slots(int start_idx, int new_count)
{
	int k;

	if (start_idx < 0)
		start_idx = 0;
	if (new_count > FORGE_MAX_LIVE_INSTANCES)
		new_count = FORGE_MAX_LIVE_INSTANCES;
	for (k = start_idx; k < new_count; k++)
	{
		memset(&g_forge.live_instances[k], 0, sizeof(struct forge_live_instance));
		g_forge.live_instances[k].object_index = NONE;
		g_forge.live_instances[k].actor_index = NONE;
		g_forge.live_instances[k].edit_entry_index = -1;
		g_forge.live_instances[k].netgame_flag_type = -1;
		g_forge.live_instances[k].net_grab_owner = OF_GRAB_OWNER_NONE;
		g_forge.live_instances[k].net_grab_ms = 0u;
		g_forge.live_instances[k].net_edit_seq = 0u;
	}
}

static void fn_send_nack_force(long machine_index, int32_t live_idx, int reason)
{
	char nack[64];
	if (machine_index < 0 || machine_index >= FORGE_MAX_CLIENT_MACHINES)
		return;
	snprintf(nack, sizeof(nack), "!FNACK:%d:%d", (int)live_idx, reason);
	forge_send_packet_to_machine(machine_index, nack);
}

static void fn_send_nack(long machine_index, int32_t live_idx, int reason)
{
	unsigned long now;
	if (machine_index < 0 || machine_index >= FORGE_MAX_CLIENT_MACHINES)
		return;
	now = system_milliseconds();
	if (s_host_last_nack_ms[machine_index] != 0 &&
		(now - s_host_last_nack_ms[machine_index]) < 250UL)
	{
		return;
	}
	s_host_last_nack_ms[machine_index] = now;
	fn_send_nack_force(machine_index, live_idx, reason);
}

static void fn_release_grab_leases_for_owner(int owner_code, int exclude_machine)
{
	int32_t k;
	for (k = 0; k < g_forge.live_instance_count; k++)
	{
		struct forge_live_instance *inst = &g_forge.live_instances[k];
		if (!inst->active || (int)inst->net_grab_owner != owner_code)
			continue;
		inst->net_grab_owner = OF_GRAB_OWNER_NONE;
		inst->net_grab_ms = 0u;
		inst->net_edit_seq++;
		if (inst->object_index != NONE)
		{
			int obj_abs = (int)DATUM_INDEX_TO_ABSOLUTE_INDEX(inst->object_index);
			if (obj_abs >= 0 && obj_abs < FORGE_MAX_TRACKED_NET_OBJECTS)
				g_net_obj_is_held[obj_abs] = 0;
		}
		forge_3d_move_instance_ext(k, inst->x, inst->y, inst->z, inst->yaw, inst->pitch, inst->roll, 0, 0);
		{
			char fg[48];
			snprintf(fg, sizeof(fg), "!FG:%d:0", (int)k);
			forge_broadcast_packet_to_clients(fg, exclude_machine);
		}
		forge_network_send_transform_ext(
			k, inst->object_index,
			inst->x, inst->y, inst->z,
			inst->yaw, inst->pitch, inst->roll,
			0, 1);
	}
}

void forge_network_send_grab_lease(int32_t live_idx, int acquiring)
{
	char msg[48];
	if (!forge_is_multiplayer_session() || live_idx < 0 || live_idx >= FORGE_MAX_LIVE_INSTANCES)
		return;
	if (game_connection() == _game_connection_network_client)
	{
		snprintf(msg, sizeof(msg), "!FG:%d:%d", (int)live_idx, acquiring ? 1 : 0);
		forge_send_packet_to_host(msg);
	}
	else if (game_connection() == _game_connection_network_server)
	{
		struct forge_live_instance *inst = &g_forge.live_instances[live_idx];
		if (acquiring)
		{
			if (inst->locked)
				return;
			if (OF_GRAB_OWNER_IS_CLIENT(inst->net_grab_owner))
			{
				fn_send_nack_force(OF_GRAB_OWNER_CLIENT_IDX(inst->net_grab_owner), live_idx, 3);
			}
			inst->net_grab_owner = OF_GRAB_OWNER_HOST;
			inst->net_grab_ms = system_milliseconds();
			inst->net_edit_seq++;
			snprintf(msg, sizeof(msg), "!FG:%d:%d", (int)live_idx, OF_GRAB_OWNER_HOST);
			forge_broadcast_packet_to_clients(msg, -1);
		}
		else if (inst->net_grab_owner == OF_GRAB_OWNER_HOST)
		{
			inst->net_grab_owner = OF_GRAB_OWNER_NONE;
			inst->net_grab_ms = 0u;
			inst->net_edit_seq++;
			snprintf(msg, sizeof(msg), "!FG:%d:0", (int)live_idx);
			forge_broadcast_packet_to_clients(msg, -1);
		}
	}
}

static int forge_object_is_network_shared(long obj_idx);
static int32_t forge_resolve_target_live_idx(int live_idx, int obj_abs);

static int fn_host_check_edit_auth(long machine_index, int32_t target_idx)
{
	struct forge_live_instance const *inst;
	if (target_idx < 0 || target_idx >= g_forge.live_instance_count)
		return 0;
	inst = &g_forge.live_instances[target_idx];
	if (!inst->active)
		return 0;
	if (inst->locked)
	{
		char fl[48];
		fn_send_nack(machine_index, target_idx, 2);
		snprintf(fl, sizeof(fl), "!FL:%d:1", (int)target_idx);
		forge_send_packet_to_machine(machine_index, fl);
		return 0;
	}
	if (inst->net_grab_owner != OF_GRAB_OWNER_NONE &&
		inst->net_grab_owner != OF_GRAB_OWNER_CLIENT(machine_index))
	{
		char fg[48];
		fn_send_nack(machine_index, target_idx, 3);
		snprintf(fg, sizeof(fg), "!FG:%d:%d", (int)target_idx, (int)inst->net_grab_owner);
		forge_send_packet_to_machine(machine_index, fg);
		return 0;
	}
	return 1;
}

static void fn_host_resync_transform_to_machine(long machine_index, int32_t target_idx)
{
	struct forge_live_instance const *inst;
	char msg[128];
	int obj_abs = -1;
	int yaw_cr, pitch_cr, roll_cr, held_flag;

	if (machine_index < 0 || machine_index >= FORGE_MAX_CLIENT_MACHINES ||
		target_idx < 0 || target_idx >= g_forge.live_instance_count)
		return;
	inst = &g_forge.live_instances[target_idx];
	if (!inst->active)
		return;
	if (inst->object_index != NONE && forge_object_is_network_shared(inst->object_index))
		obj_abs = (int)DATUM_INDEX_TO_ABSOLUTE_INDEX(inst->object_index);
	yaw_cr = (int)(inst->yaw * 100.0f);
	pitch_cr = (int)(inst->pitch * 100.0f);
	roll_cr = (int)(inst->roll * 100.0f);
	held_flag = (inst->net_grab_owner != OF_GRAB_OWNER_NONE) ? 1 : 0;
	snprintf(msg, sizeof(msg), "!FM:%d:%d:%.2f:%.2f:%.2f:%d:%d:%d:%d",
		(int)target_idx, obj_abs, inst->x, inst->y, inst->z, yaw_cr, pitch_cr, roll_cr, held_flag);
	forge_send_packet_to_machine(machine_index, msg);
}

uint32_t forge_catalog_entry_hash(uint32_t group_tag, char const *tag_path)
{
	uint32_t h = 2166136261u;
	char const *p;

	h = (h ^ ((group_tag >> 24) & 0xFF)) * 16777619u;
	h = (h ^ ((group_tag >> 16) & 0xFF)) * 16777619u;
	h = (h ^ ((group_tag >> 8) & 0xFF)) * 16777619u;
	h = (h ^ (group_tag & 0xFF)) * 16777619u;

	if (tag_path)
	{
		for (p = tag_path; *p; p++)
		{
			unsigned char c = (unsigned char)*p;
			if (c == '/')
				c = '\\';
			else if (c >= 'A' && c <= 'Z')
				c = (unsigned char)(c - 'A' + 'a');
			h = (h ^ c) * 16777619u;
		}
	}
	return h ? h : 1u;
}

struct forge_catalog_entry const *forge_find_catalog_entry_by_hash(uint32_t hash)
{
	static struct forge_catalog_entry s_fallback_entry;
	long tag_count = 0;
	struct forge_net_tag_instance const *instances;
	int i;

	if (!g_forge.initialized)
		forge_runtime_init();
	else if (g_forge.catalog_count == 0)
		forge_runtime_reload_catalogs();

	for (i = 0; i < g_forge.catalog_count; i++)
	{
		if (forge_catalog_entry_hash(g_forge.catalog[i].group_tag, g_forge.catalog[i].tag_path) == hash)
			return &g_forge.catalog[i];
	}
	/* Fallback 1: check active live instances (e.g. copied base-map objects or virtual markers) */
	for (i = 0; i < g_forge.live_instance_count; i++)
	{
		struct forge_live_instance const *inst = &g_forge.live_instances[i];
		if (inst->active && inst->tag_path[0] &&
			forge_catalog_entry_hash(inst->group_tag, inst->tag_path) == hash)
		{
			memset(&s_fallback_entry, 0, sizeof(s_fallback_entry));
			s_fallback_entry.group_tag = inst->group_tag;
			snprintf(s_fallback_entry.tag_path, sizeof(s_fallback_entry.tag_path), "%s", inst->tag_path);
			s_fallback_entry.source_cache_id = inst->source_cache_id;
			return &s_fallback_entry;
		}
	}
	/* Fallback 2: check all loaded map tag instances (e.g. map-local mp_warthog/ghost_mp when stock catalog deduplicated them) */
	instances = (struct forge_net_tag_instance const *)cache_files_tag_instances(&tag_count);
	if (instances && tag_count > 0)
	{
		long t;
		for (t = 0; t < tag_count; t++)
		{
			struct forge_net_tag_instance const *ti = &instances[t];
			uint32_t grp;
			if (ti->tag_index == NONE || !ti->name || !ti->name[0] || !ti->base_address)
				continue;
			grp = (uint32_t)ti->group_tag;
			if (grp != 'scen' && grp != 'vehi' && grp != 'weap' &&
				grp != 'eqip' && grp != 'bipd' && grp != 'mach' &&
				grp != 'lifi' && grp != 'actv')
			{
				continue;
			}
			if (forge_catalog_entry_hash(grp, ti->name) == hash)
			{
				memset(&s_fallback_entry, 0, sizeof(s_fallback_entry));
				s_fallback_entry.group_tag = grp;
				snprintf(s_fallback_entry.tag_path, sizeof(s_fallback_entry.tag_path), "%s", ti->name);
				s_fallback_entry.source_cache_id = 3;
				return &s_fallback_entry;
			}
		}
	}
	return NULL;
}

static void forge_send_packet_to_host(char const *text)
{
	struct forge_packet pkt;
	if (!text || !text[0])
		return;
	memset(&pkt, 0, sizeof(pkt));
	pkt.msg.player_index = 0;
	pkt.msg.flags = 0;
	snprintf(pkt.msg.text, sizeof(pkt.msg.text), "%s", text);
	distributed_send(&pkt, _distributed_message_forge_up, 1, sizeof(pkt), _distributed_to_host_reliably);
}

static void forge_send_packet_to_machine(long machine_index, char const *text)
{
	struct forge_packet pkt;
	if (!text || !text[0] || machine_index < 0)
		return;
	memset(&pkt, 0, sizeof(pkt));
	pkt.msg.player_index = 0;
	pkt.msg.flags = 0;
	snprintf(pkt.msg.text, sizeof(pkt.msg.text), "%s", text);
	distributed_send_to_machine_reliably(machine_index, &pkt, _distributed_message_forge_down, 1, sizeof(pkt));
}

static void forge_broadcast_packet_to_clients(char const *text, long exclude_machine_index)
{
	long machines[FORGE_MAX_CLIENT_MACHINES];
	short count, i;

	if (!text || !text[0])
		return;
	count = distributed_client_machines(machines, FORGE_MAX_CLIENT_MACHINES);
	for (i = 0; i < count; i++)
	{
		if (machines[i] != exclude_machine_index)
			forge_send_packet_to_machine(machines[i], text);
	}
}

/* a packet of Forge's from the host to one client, or to all of them (-1);
a client's goes to the host (openforge_map_settings.c) */
void forge_network_send_text(long machine_index, char const *text)
{
	if (!forge_is_multiplayer_session())
		return;
	if (game_connection() == _game_connection_network_client)
		forge_send_packet_to_host(text);
	else if (game_connection() == _game_connection_network_server)
	{
		if (machine_index >= 0)
			forge_send_packet_to_machine(machine_index, text);
		else
			forge_broadcast_packet_to_clients(text, -1);
	}
}

void forge_network_reset_session(void)
{
	int i;
	g_last_transform_send_ms = 0;
	g_last_monitor_send_ms = 0;
	g_last_monitor_sent_x = 0.0f;
	g_last_monitor_sent_y = 0.0f;
	g_last_monitor_sent_z = 0.0f;
	g_last_monitor_sent_yaw = 0.0f;
	g_last_monitor_sent_pitch = 0.0f;
	g_client_requested_full_sync = 0;
	g_client_join_ms = system_milliseconds();

	memset(g_forge.player_is_monitor, 0, sizeof(g_forge.player_is_monitor));
	memset(g_forge.player_monitor_avatar, 0, sizeof(g_forge.player_monitor_avatar));
	memset(g_forge.player_has_monitor_pos, 0, sizeof(g_forge.player_has_monitor_pos));
	memset(g_forge.player_monitor_pos, 0, sizeof(g_forge.player_monitor_pos));
	memset(g_forge.player_monitor_yaw, 0, sizeof(g_forge.player_monitor_yaw));
	memset(g_forge.player_monitor_pitch, 0, sizeof(g_forge.player_monitor_pitch));
	memset(g_forge.player_has_render_pos, 0, sizeof(g_forge.player_has_render_pos));
	memset(g_forge.player_monitor_render_pos, 0, sizeof(g_forge.player_monitor_render_pos));
	memset(g_forge.player_monitor_render_yaw, 0, sizeof(g_forge.player_monitor_render_yaw));
	memset(g_forge.player_monitor_render_pitch, 0, sizeof(g_forge.player_monitor_render_pitch));

	for (i = 0; i < FORGE_MAX_TRACKED_NET_OBJECTS; i++)
	{
		g_net_obj_def_index[i] = NONE;
		g_net_obj_live_index[i] = -1;
		g_net_obj_is_held[i] = 0;
		g_net_obj_has_deferred_create[i] = 0;
	}
	for (i = 0; i < FORGE_MAX_CLIENT_MACHINES; i++)
	{
		g_host_machine_known[i] = 0;
		g_host_machine_sync_cursor[i] = -1;
		g_host_machine_mon_synced[i] = 0;
		g_host_machine_last_fq_ms[i] = 0;
		g_host_machine_fs_window_ms[i] = 0;
		g_host_machine_fs_count[i] = 0;
		s_machine_perm[i] = OF_PERM_FULL;
		s_host_last_nack_ms[i] = 0;
	}
	memset(g_host_machine_rates, 0, sizeof(g_host_machine_rates));
	s_host_only_delete_bake = 0;
	s_host_last_lease_sweep_ms = 0;
}

static int forge_object_is_network_shared(long obj_idx)
{
	struct object_datum *obj;
	if (obj_idx == NONE)
		return 0;
	obj = (struct object_datum *)object_try_and_get_and_verify_type(obj_idx, (unsigned long)-1);
	if (!obj)
		return 0;
	return TEST_FLAG(_object_mask_unit | _object_mask_item, obj->object.type) ? 1 : 0;
}

static void forge_format_host_spawn_packet(
	char *out_buf,
	size_t out_size,
	int32_t live_idx,
	uint32_t group_tag,
	char const *tag_path,
	long obj_idx,
	float x, float y, float z,
	float yaw, float pitch, float roll,
	int16_t team_designator)
{
	uint32_t hash = forge_catalog_entry_hash(group_tag, tag_path);
	unsigned int obj_enc = 0u;
	int yaw_cr = (int)(yaw * 100.0f);
	int pitch_cr = (int)(pitch * 100.0f);
	int roll_cr = (int)(roll * 100.0f);

	if (obj_idx != NONE && forge_object_is_network_shared(obj_idx))
	{
		struct object_datum *obj = (struct object_datum *)object_try_and_get_and_verify_type(obj_idx, (unsigned long)-1);
		if (obj)
		{
			unsigned int base_enc = (unsigned int)((DATUM_INDEX_TO_ABSOLUTE_INDEX(obj_idx) + 1) & 0x3FFFu);
			unsigned int weap0_enc = 0u;
			if (TEST_FLAG(_object_mask_unit, obj->object.type))
			{
				struct unit_datum *unit = (struct unit_datum *)obj;
				if (unit->unit.weapon_object_indices[0] != NONE &&
					forge_object_is_network_shared(unit->unit.weapon_object_indices[0]))
				{
					weap0_enc = (unsigned int)((DATUM_INDEX_TO_ABSOLUTE_INDEX(unit->unit.weapon_object_indices[0]) + 1) & 0x3FFFu);
				}
			}
			obj_enc = base_enc | (weap0_enc << 14);
		}
	}
	if (live_idx >= 0 && g_forge.grabbed_live_index == live_idx)
	{
		obj_enc |= (1u << 28);
	}

	/* (a far object's line, at two places, can be past the packet's 63
	letters, and cut short it is dropped: fewer places then, which the
	reader's %f takes alike) */
	{
		static char const *const s_formats[] = {
			"!FH:%X:%08X:%X:%.2f:%.2f:%.2f:%d:%d:%d:%d",
			"!FH:%X:%08X:%X:%.1f:%.1f:%.1f:%d:%d:%d:%d",
			"!FH:%X:%08X:%X:%.0f:%.0f:%.0f:%d:%d:%d:%d"
		};
		int f;

		for (f = 0; f < 3; f++)
		{
			int length = snprintf(
				out_buf,
				out_size,
				s_formats[f],
				(unsigned int)live_idx,
				(unsigned int)hash,
				obj_enc,
				x, y, z,
				yaw_cr, pitch_cr, roll_cr,
				(int)team_designator);

			if (length >= 0 && (size_t)length < out_size)
				break;
		}
	}
}

void forge_network_send_monitor_mode(int is_monitor, float x, float y, float z, float yaw, float pitch)
{
	char msg[64];
	int local_p_abs;
	int yaw_cr = (int)(yaw * 100.0f);
	int pitch_cr = (int)(pitch * 100.0f);

	if (!forge_is_multiplayer_session())
		return;

	local_p_abs = forge_get_local_player_abs_index();
	if (local_p_abs < 0 || local_p_abs >= 128)
		local_p_abs = 0;

	g_last_monitor_send_ms = system_milliseconds();
	g_last_monitor_sent_x = x;
	g_last_monitor_sent_y = y;
	g_last_monitor_sent_z = z;
	g_last_monitor_sent_yaw = yaw;
	g_last_monitor_sent_pitch = pitch;

	snprintf(
		msg,
		sizeof(msg),
		"!FT:%d:%d:%.2f:%.2f:%.2f:%d:%d:%d",
		local_p_abs,
		is_monitor ? 1 : 0,
		x, y, z,
		yaw_cr, pitch_cr,
		(int)g_forge.monitor_avatar);

	if (game_connection() == _game_connection_network_client)
	{
		forge_send_packet_to_host(msg);
	}
	else if (game_connection() == _game_connection_network_server)
	{
		forge_broadcast_packet_to_clients(msg, -1);
	}
}

void forge_network_sync_tick(void)
{
	unsigned long now;

	if (!forge_is_multiplayer_session())
		return;

	now = system_milliseconds();

	/* Broadcast local Monitor flight position/aiming at 20 Hz when moving/aiming, or 2.5 Hz when stationary */
	if (g_forge.mode == _forge_mode_3d_monitor)
	{
		float dx = g_forge.cam_x - g_last_monitor_sent_x;
		float dy = g_forge.cam_y - g_last_monitor_sent_y;
		float dz = g_forge.cam_z - g_last_monitor_sent_z;
		float dyaw = g_forge.cam_yaw - g_last_monitor_sent_yaw;
		float dpitch = g_forge.cam_pitch - g_last_monitor_sent_pitch;
		int moved = (dx * dx + dy * dy + dz * dz > 0.0004f) ||
					(dyaw * dyaw + dpitch * dpitch > 0.0001f);
		unsigned long min_interval = moved ? 50u : 400u;
		if (now - g_last_monitor_send_ms >= min_interval)
		{
			forge_network_send_monitor_mode(1, g_forge.cam_x, g_forge.cam_y, g_forge.cam_z, g_forge.cam_yaw, g_forge.cam_pitch);
		}
	}

	if (game_connection() == _game_connection_network_client)
	{
		if (!g_client_requested_full_sync && g_forge.monitor_cam_initialized && (now - g_client_join_ms >= 250))
		{
			g_client_requested_full_sync = 1;
			forge_send_packet_to_host("!FP:0:00000000");
			forge_send_packet_to_host("!FQ");
			if (g_forge.mode == _forge_mode_3d_monitor)
				forge_network_send_monitor_mode(1, g_forge.cam_x, g_forge.cam_y, g_forge.cam_z, g_forge.cam_yaw, g_forge.cam_pitch);
		}
		{
			int32_t held_idx = (g_forge.grabbed_live_index >= 0) ? g_forge.grabbed_live_index : -1;
			if (held_idx >= 0)
			{
				if (held_idx != s_client_last_grab_live_idx || (now - s_client_last_grab_heartbeat_ms) >= 8000UL)
				{
					s_client_last_grab_live_idx = held_idx;
					s_client_last_grab_heartbeat_ms = now;
					forge_network_send_grab_lease(held_idx, 1);
				}
			}
			else
			{
				s_client_last_grab_live_idx = -1;
				s_client_last_grab_heartbeat_ms = 0;
			}
		}
	}
	else if (game_connection() == _game_connection_network_server)
	{
		long machines[FORGE_MAX_CLIENT_MACHINES];
		uint8_t active_mask[FORGE_MAX_CLIENT_MACHINES];
		short count, i;
		int m;

		memset(active_mask, 0, sizeof(active_mask));
		count = distributed_client_machines(machines, FORGE_MAX_CLIENT_MACHINES);
		for (i = 0; i < count; i++)
		{
			long midx = machines[i];
			if (midx >= 0 && midx < FORGE_MAX_CLIENT_MACHINES)
			{
				active_mask[midx] = 1;
				if (!g_host_machine_known[midx])
				{
					g_host_machine_known[midx] = 1;
					g_host_machine_sync_cursor[midx] = 0;
					g_host_machine_mon_synced[midx] = 0;
				}
			}
		}

		for (m = 0; m < FORGE_MAX_CLIENT_MACHINES; m++)
		{
			int packets_sent = 0;
			if (!active_mask[m])
			{
				if (g_host_machine_known[m])
					fn_release_grab_leases_for_owner(OF_GRAB_OWNER_CLIENT(m), -1);
				g_host_machine_known[m] = 0;
				g_host_machine_sync_cursor[m] = -1;
				g_host_machine_mon_synced[m] = 0;
				g_host_machine_last_fq_ms[m] = 0;
				g_host_machine_fs_window_ms[m] = 0;
				g_host_machine_fs_count[m] = 0;
				s_machine_perm[m] = OF_PERM_FULL;
				s_host_last_nack_ms[m] = 0;
				memset(&g_host_machine_rates[m], 0, sizeof(g_host_machine_rates[m]));
				continue;
			}

			/* Sync all active Monitor players, env lighting, & permissions to newly joined client machine */
			if (!g_host_machine_mon_synced[m])
			{
				int p_abs;
				for (p_abs = 0; p_abs < 128; p_abs++)
				{
					if (g_forge.player_is_monitor[p_abs])
					{
						char msg[64];
						snprintf(
							msg,
							sizeof(msg),
							"!FT:%d:1:%.2f:%.2f:%.2f:%d:%d:%d",
							p_abs,
							g_forge.player_monitor_pos[p_abs][0],
							g_forge.player_monitor_pos[p_abs][1],
							g_forge.player_monitor_pos[p_abs][2],
							(int)(g_forge.player_monitor_yaw[p_abs] * 100.0f),
							(int)(g_forge.player_monitor_pitch[p_abs] * 100.0f),
							(int)g_forge.player_monitor_avatar[p_abs]);
						forge_send_packet_to_machine(m, msg);
						packets_sent++;
					}
				}
				{
					struct openforge_env_state const *ev = openforge_env_get();
					char msg[64];
					snprintf(msg, sizeof(msg), "!FEV:%d:%d:%d:%d:%d:%d:%d",
						(int)ev->sun_azimuth_deg, (int)ev->sun_elevation_deg,
						ev->outdoor_override ? (int)(ev->outdoor_density * 100.0f) : -1,
						(int)(ev->outdoor_color[0] * 255.0f),
						(int)(ev->outdoor_color[1] * 255.0f),
						(int)(ev->outdoor_color[2] * 255.0f),
						ev->sun_override ? 1 : 0);
					forge_send_packet_to_machine(m, msg);
					snprintf(msg, sizeof(msg), "!FPR:%d:%d:%d", m, (int)s_machine_perm[m], s_host_only_delete_bake ? 1 : 0);
					forge_send_packet_to_machine(m, msg);
				}
				g_host_machine_mon_synced[m] = 1;
			}

			/* Drip-feed up to 6 live_instances per tick to newly joined client machine */
			while (g_host_machine_sync_cursor[m] >= 0 &&
				   g_host_machine_sync_cursor[m] < g_forge.live_instance_count &&
				   packets_sent < 6)
			{
				int32_t idx = g_host_machine_sync_cursor[m]++;
				struct forge_live_instance const *inst = &g_forge.live_instances[idx];
				char msg[64];

				if (!inst->active)
				{
					if (inst->is_default_scenario_object)
					{
						snprintf(msg, sizeof(msg), "!FD:%d:-1", (int)idx);
						forge_send_packet_to_machine(m, msg);
						packets_sent++;
					}
				}
				/* (a map's own volume: each machine adopted it, so where it is now) */
				else if (forge_volume_get(idx) && forge_volume_get(idx)->map_index >= 0)
				{
					snprintf(msg, sizeof(msg), "!FM:%d:-1:%.2f:%.2f:%.2f:%d:%d:%d:0", (int)idx, inst->x, inst->y, inst->z,
						(int)(inst->yaw * 100.0f), (int)(inst->pitch * 100.0f), (int)(inst->roll * 100.0f));
					forge_send_packet_to_machine(m, msg);
					packets_sent++;
				}
				else if (!inst->is_default_scenario_object)
				{
					int tele_usage = forge_3d_teleporter_net_usage(idx);

					/* (a teleporter's scenery: its role and channel as its team) */
					forge_format_host_spawn_packet(
						msg,
						sizeof(msg),
						idx,
						inst->group_tag,
						inst->tag_path,
						inst->object_index,
						inst->x, inst->y, inst->z,
						inst->yaw, inst->pitch, inst->roll,
						(tele_usage >= 0 && inst->group_tag != 'tele') ? (int16_t)tele_usage : inst->team_designator);
					forge_send_packet_to_machine(m, msg);
					packets_sent++;
					/* (and its SCALE: the joiner makes the scenery itself) */
					if (inst->scale > 0.0f)
					{
						snprintf(msg, sizeof(msg), "!FZ:%d:%d", (int)idx, (int)(inst->scale * 1000.0f + 0.5f));
						forge_send_packet_to_machine(m, msg);
						packets_sent++;
					}
				}
				else if (inst->edit_entry_index >= 0)
				{
					int obj_abs = (inst->object_index != NONE && forge_object_is_network_shared(inst->object_index))
									  ? (int)DATUM_INDEX_TO_ABSOLUTE_INDEX(inst->object_index)
									  : -1;
					int is_held = (g_forge.grabbed_live_index == idx) ? 1 : 0;
					snprintf(
						msg,
						sizeof(msg),
						"!FM:%d:%d:%.2f:%.2f:%.2f:%d:%d:%d:%d",
						(int)idx,
						obj_abs,
						inst->x, inst->y, inst->z,
						(int)(inst->yaw * 100.0f),
						(int)(inst->pitch * 100.0f),
						(int)(inst->roll * 100.0f),
						is_held);
					forge_send_packet_to_machine(m, msg);
					packets_sent++;
				}
				/* (an AI spawn's settings and GOAL) */
				if (inst->active && inst->group_tag == FORGE_GROUP_AI_SPAWN)
				{
					if (forge_ai_spawn_packet(idx, msg, sizeof(msg)))
					{
						forge_send_packet_to_machine(m, msg);
						packets_sent++;
					}
					if (forge_ai_goal_packet(idx, msg, sizeof(msg)))
					{
						forge_send_packet_to_machine(m, msg);
						packets_sent++;
					}
				}
				/* (a volume's shape, size and effect; an emitter's DEAL DAMAGE off) */
				if (inst->active && forge_volume_packet(idx, msg, sizeof(msg)))
				{
					forge_send_packet_to_machine(m, msg);
					packets_sent++;
				}
				if (inst->active && inst->no_damage)
				{
					snprintf(msg, sizeof(msg), "!FN:%d:1", (int)idx);
					forge_send_packet_to_machine(m, msg);
					packets_sent++;
				}
				/* (a scenery's COLLISION off) */
				if (inst->active && inst->no_collision)
				{
					snprintf(msg, sizeof(msg), "!FK:%d:1", (int)idx);
					forge_send_packet_to_machine(m, msg);
					packets_sent++;
				}
				/* (a door's OPENS CLOSED ONLY) */
				if (inst->active && inst->closed_door)
				{
					snprintf(msg, sizeof(msg), "!FC:%d:1", (int)idx);
					forge_send_packet_to_machine(m, msg);
					packets_sent++;
				}
				/* (a map's own teleporter, as it is set now) */
				if (inst->active && inst->is_default_scenario_object && forge_3d_teleporter_net_usage(idx) >= 0)
				{
					snprintf(msg, sizeof(msg), "!FU:%d:%d", (int)idx, forge_3d_teleporter_net_usage(idx));
					forge_send_packet_to_machine(m, msg);
					packets_sent++;
				}
				if (inst->active && inst->locked)
				{
					snprintf(msg, sizeof(msg), "!FL:%d:1", (int)idx);
					forge_send_packet_to_machine(m, msg);
					packets_sent++;
				}
				if (inst->active && inst->net_grab_owner != OF_GRAB_OWNER_NONE)
				{
					snprintf(msg, sizeof(msg), "!FG:%d:%d", (int)idx, (int)inst->net_grab_owner);
					forge_send_packet_to_machine(m, msg);
					packets_sent++;
				}
				if (inst->active &&
					(inst->physics_mode != 0 || inst->group_id != 0 || inst->respawn_timer_sec > 0 ||
					 (inst->gametype_flags != 0 && inst->gametype_flags != 0x0FFFu)))
				{
					forge_format_props_packet(msg, sizeof(msg), idx, inst);
					forge_send_packet_to_machine(m, msg);
					packets_sent++;
				}
			}

			if (g_host_machine_sync_cursor[m] >= g_forge.live_instance_count)
				g_host_machine_sync_cursor[m] = -1;
		}
		if (s_host_last_lease_sweep_ms == 0 || (now - s_host_last_lease_sweep_ms) >= 1000UL)
		{
			int32_t k;
			s_host_last_lease_sweep_ms = now;
			for (k = 0; k < g_forge.live_instance_count; k++)
			{
				struct forge_live_instance *inst = &g_forge.live_instances[k];
				if (inst->active && OF_GRAB_OWNER_IS_CLIENT(inst->net_grab_owner) &&
					inst->net_grab_ms != 0u &&
					((uint32_t)now - inst->net_grab_ms) > 20000u)
				{
					int old_machine = OF_GRAB_OWNER_CLIENT_IDX(inst->net_grab_owner);
					inst->net_grab_owner = OF_GRAB_OWNER_NONE;
					inst->net_grab_ms = 0u;
					inst->net_edit_seq++;
					if (inst->object_index != NONE)
					{
						int obj_abs = (int)DATUM_INDEX_TO_ABSOLUTE_INDEX(inst->object_index);
						if (obj_abs >= 0 && obj_abs < FORGE_MAX_TRACKED_NET_OBJECTS)
							g_net_obj_is_held[obj_abs] = 0;
					}
					forge_3d_move_instance_ext(k, inst->x, inst->y, inst->z, inst->yaw, inst->pitch, inst->roll, 0, 0);
					fn_send_nack_force(old_machine, k, 3);
					{
						char fg[48];
						snprintf(fg, sizeof(fg), "!FG:%d:0", (int)k);
						forge_broadcast_packet_to_clients(fg, -1);
					}
					forge_network_send_transform_ext(
						k, inst->object_index,
						inst->x, inst->y, inst->z,
						inst->yaw, inst->pitch, inst->roll,
						0, 1);
				}
			}
		}
	}
}

void forge_network_send_spawn_ext(
	int32_t live_idx,
	uint32_t group_tag,
	char const *tag_path,
	uint8_t source_cache_id,
	float x, float y, float z,
	float yaw, float pitch, float roll,
	int16_t team_designator,
	long host_obj_idx,
	long host_def_idx)
{
	char msg[64];
	uint32_t hash;

	(void)source_cache_id;
	if (!forge_is_multiplayer_session() || !tag_path || !tag_path[0])
		return;

	hash = forge_catalog_entry_hash(group_tag, tag_path);

	if (host_obj_idx != NONE && forge_object_is_network_shared(host_obj_idx))
	{
		int obj_abs = (int)DATUM_INDEX_TO_ABSOLUTE_INDEX(host_obj_idx);
		if (obj_abs >= 0 && obj_abs < FORGE_MAX_TRACKED_NET_OBJECTS)
		{
			if (host_def_idx != NONE)
				g_net_obj_def_index[obj_abs] = host_def_idx;
			if (live_idx >= 0)
				g_net_obj_live_index[obj_abs] = live_idx;
		}
	}

	if (game_connection() == _game_connection_network_client)
	{
		snprintf(
			msg,
			sizeof(msg),
			"!FS:%08X:%.2f:%.2f:%.2f:%d:%d:%d:%d",
			(unsigned int)hash,
			x, y, z,
			(int)(yaw * 100.0f),
			(int)(pitch * 100.0f),
			(int)(roll * 100.0f),
			(int)team_designator);
		forge_send_packet_to_host(msg);
	}
	else if (game_connection() == _game_connection_network_server)
	{
		forge_format_host_spawn_packet(
			msg,
			sizeof(msg),
			live_idx,
			group_tag,
			tag_path,
			host_obj_idx,
			x, y, z,
			yaw, pitch, roll,
			team_designator);
		forge_broadcast_packet_to_clients(msg, -1);
	}
}

void forge_network_send_transform_ext(
	int32_t live_idx,
	long obj_idx,
	float x, float y, float z,
	float yaw, float pitch, float roll,
	int is_held,
	int immediate)
{
	unsigned long now;
	char msg[64];
	int obj_abs;

	if (!forge_is_multiplayer_session())
		return;

	now = system_milliseconds();
	if (!immediate && (now - g_last_transform_send_ms < 50))
		return;
	g_last_transform_send_ms = now;

	obj_abs = (obj_idx != NONE && forge_object_is_network_shared(obj_idx))
				  ? (int)DATUM_INDEX_TO_ABSOLUTE_INDEX(obj_idx)
				  : -1;
	if (obj_abs < 0 && obj_idx == NONE && live_idx >= 0 && live_idx < g_forge.live_instance_count)
	{
		uint32_t grp = g_forge.live_instances[live_idx].group_tag;
		if (grp == 'vehi' || grp == 'weap' || grp == 'eqip' || grp == 'bipd' || grp == 'actv')
		{
			int k;
			for (k = 0; k < FORGE_MAX_TRACKED_NET_OBJECTS; k++)
			{
				if (g_net_obj_live_index[k] == live_idx)
				{
					obj_abs = k;
					break;
				}
			}
		}
	}
	if (obj_abs >= 0 && obj_abs < FORGE_MAX_TRACKED_NET_OBJECTS)
	{
		g_net_obj_is_held[obj_abs] = is_held ? 1 : 0;
	}

	snprintf(
		msg,
		sizeof(msg),
		"!FM:%d:%d:%.2f:%.2f:%.2f:%d:%d:%d:%d",
		(int)live_idx,
		obj_abs,
		x, y, z,
		(int)(yaw * 100.0f),
		(int)(pitch * 100.0f),
		(int)(roll * 100.0f),
		is_held ? 1 : 0);

	if (game_connection() == _game_connection_network_client)
	{
		forge_send_packet_to_host(msg);
	}
	else if (game_connection() == _game_connection_network_server)
	{
		forge_broadcast_packet_to_clients(msg, -1);
	}
}

void forge_network_send_delete_ext(int32_t live_idx, long obj_idx)
{
	char msg[64];
	int obj_abs;
	int k;

	if (!forge_is_multiplayer_session())
		return;

	obj_abs = (obj_idx != NONE && forge_object_is_network_shared(obj_idx))
				  ? (int)DATUM_INDEX_TO_ABSOLUTE_INDEX(obj_idx)
				  : -1;
	for (k = 0; k < FORGE_MAX_TRACKED_NET_OBJECTS; k++)
	{
		if (g_net_obj_live_index[k] == live_idx)
		{
			if (obj_abs < 0)
				obj_abs = k;
			g_net_obj_live_index[k] = -1;
			g_net_obj_is_held[k] = 0;
		}
	}
	if (obj_abs >= 0 && obj_abs < FORGE_MAX_TRACKED_NET_OBJECTS)
	{
		g_net_obj_live_index[obj_abs] = -1;
		g_net_obj_is_held[obj_abs] = 0;
	}
	snprintf(msg, sizeof(msg), "!FD:%d:%d", (int)live_idx, obj_abs);

	if (game_connection() == _game_connection_network_client)
	{
		forge_send_packet_to_host(msg);
	}
	else if (game_connection() == _game_connection_network_server)
	{
		forge_broadcast_packet_to_clients(msg, -1);
	}
}

void forge_network_send_marker_usage(int32_t live_idx, int16_t usage)
{
	char msg[64];

	if (!forge_is_multiplayer_session())
		return;

	snprintf(msg, sizeof(msg), "!FU:%d:%d", (int)live_idx, (int)usage);
	if (game_connection() == _game_connection_network_client)
	{
		forge_send_packet_to_host(msg);
	}
	else if (game_connection() == _game_connection_network_server)
	{
		forge_broadcast_packet_to_clients(msg, -1);
	}
}

void forge_network_send_always_spawn(int32_t live_idx, int on)
{
	char msg[64];

	if (!forge_is_multiplayer_session())
		return;

	snprintf(msg, sizeof(msg), "!FV:%d:%d", (int)live_idx, on ? 1 : 0);
	if (game_connection() == _game_connection_network_client)
	{
		forge_send_packet_to_host(msg);
	}
	else if (game_connection() == _game_connection_network_server)
	{
		forge_broadcast_packet_to_clients(msg, -1);
	}
}

/* a placed scenery's or effect's SCALE, in thousandths */
void forge_network_send_scale(int32_t live_idx, float scale)
{
	char msg[64];

	if (!forge_is_multiplayer_session())
		return;

	snprintf(msg, sizeof(msg), "!FZ:%d:%d", (int)live_idx, (int)(scale * 1000.0f + 0.5f));
	if (game_connection() == _game_connection_network_client)
	{
		forge_send_packet_to_host(msg);
	}
	else if (game_connection() == _game_connection_network_server)
	{
		forge_broadcast_packet_to_clients(msg, -1);
	}
}

static int32_t forge_resolve_target_live_idx(int live_idx, int obj_abs);

static void forge_network_send_text_both_ways(char const *msg)
{
	if (!forge_is_multiplayer_session())
		return;
	if (game_connection() == _game_connection_network_client)
		forge_send_packet_to_host(msg);
	else if (game_connection() == _game_connection_network_server)
		forge_broadcast_packet_to_clients(msg, -1);
}

void forge_network_send_no_damage(int32_t live_idx, int no_damage)
{
	char msg[64];

	snprintf(msg, sizeof(msg), "!FN:%d:%d", (int)live_idx, no_damage ? 1 : 0);
	forge_network_send_text_both_ways(msg);
}

void forge_network_send_no_collision(int32_t live_idx, int no_collision)
{
	char msg[64];

	snprintf(msg, sizeof(msg), "!FK:%d:%d", (int)live_idx, no_collision ? 1 : 0);
	forge_network_send_text_both_ways(msg);
}

void forge_network_send_closed_door(int32_t live_idx, int closed)
{
	char msg[64];

	snprintf(msg, sizeof(msg), "!FC:%d:%d", (int)live_idx, closed ? 1 : 0);
	forge_network_send_text_both_ways(msg);
}

void forge_network_send_lock(int32_t live_idx, int locked)
{
	char msg[64];

	snprintf(msg, sizeof(msg), "!FL:%d:%d", (int)live_idx, locked ? 1 : 0);
	forge_network_send_text_both_ways(msg);
}

void forge_network_send_extended_props(int32_t live_idx)
{
	char msg[64];
	struct forge_live_instance const *inst;

	if (!forge_is_multiplayer_session() || live_idx < 0 || live_idx >= g_forge.live_instance_count)
		return;
	inst = &g_forge.live_instances[live_idx];
	if (!inst->active)
		return;
	forge_format_props_packet(msg, sizeof(msg), live_idx, inst);
	forge_network_send_text_both_ways(msg);
}

void forge_network_send_env_sync(void)
{
	struct openforge_env_state const *ev = openforge_env_get();
	char msg[64];

	if (!forge_is_multiplayer_session() || game_connection() != _game_connection_network_server)
		return;
	snprintf(msg, sizeof(msg), "!FEV:%d:%d:%d:%d:%d:%d:%d",
		(int)ev->sun_azimuth_deg, (int)ev->sun_elevation_deg,
		ev->outdoor_override ? (int)(ev->outdoor_density * 100.0f) : -1,
		(int)(ev->outdoor_color[0] * 255.0f),
		(int)(ev->outdoor_color[1] * 255.0f),
		(int)(ev->outdoor_color[2] * 255.0f),
		ev->sun_override ? 1 : 0);
	forge_broadcast_packet_to_clients(msg, -1);
}

void forge_network_send_volume(int32_t live_idx)
{
	char msg[64];

	if (forge_volume_packet(live_idx, msg, sizeof(msg)))
		forge_network_send_text_both_ways(msg);
}

/* a !FW: packet's fields read and applied (TRUE when it is one) */
static int32_t forge_volume_packet_apply(char const *text, int (*resolve)(int live_idx))
{
	int live_idx = -1, shape = 0, effect = 0, damage = 0, sx = 200, sy = 200, sz = 200, flags = 0;
	int32_t target_idx;
	float size[3];

	/* (the flags last: a build of before sends none) */
	if (sscanf(text + 4, "%d:%d:%d:%d:%d:%d:%d:%d", &live_idx, &shape, &effect, &damage, &sx, &sy, &sz, &flags) < 7)
		return -1;
	target_idx = resolve(live_idx);
	if (target_idx < 0)
		return -1;
	size[0] = (float)sx / 100.0f;
	size[1] = (float)sy / 100.0f;
	size[2] = (float)sz / 100.0f;
	forge_volume_apply(target_idx, shape, effect, (float)damage, size, flags);
	return target_idx;
}

static int forge_volume_resolve(int live_idx)
{
	return (int)forge_resolve_target_live_idx(live_idx, -1);
}

/* an AI spawn's settings: everything but where it stands, which !FM: carries.
(the chat line's 64 bytes hold it, the actor and weapon by their hashes) */
static int forge_ai_spawn_packet(int32_t live_idx, char *msg, size_t msg_size)
{
	struct forge_ai_spawn_entry const *entry = NULL;
	uint32_t variant_hash = 0, weapon_hash = 0;

	forge_ai_spawn_net_settings(live_idx, &variant_hash, &weapon_hash, &entry);
	if (!entry)
		return 0;
	snprintf(msg, msg_size, "!FA:%X:%X:%X:%X:%X:%X:%X:%X:%X:%X:%X",
		(unsigned int)live_idx,
		(unsigned int)variant_hash,
		(unsigned int)weapon_hash,
		(unsigned int)entry->team & 0xFFFFu,
		(unsigned int)entry->unit_count,
		(unsigned int)entry->respawn_alive,
		(unsigned int)entry->respawn_delay_seconds,
		(unsigned int)entry->respawn_total,
		(unsigned int)entry->gametype_flags,
		(unsigned int)entry->detached,
		(unsigned int)forge_ai_spawn_effect_packed(entry));
	return 1;
}

/* 1 with the settings of a !FA: applied, and its marker in *target_idx */
static int forge_ai_spawn_packet_apply(char const *text, int32_t *target_idx)
{
	unsigned int live_idx = 0, variant_hash = 0, weapon_hash = 0, team = 0, count = 0, alive = 0, delay = 0, total = 0;
	unsigned int gametypes = 0, detached = 0, spawn_effect = 0;

	if (sscanf(text + 4, "%X:%X:%X:%X:%X:%X:%X:%X:%X:%X:%X", &live_idx, &variant_hash, &weapon_hash, &team, &count,
			&alive, &delay, &total, &gametypes, &detached, &spawn_effect) != 11)
	{
		return 0;
	}
	*target_idx = forge_resolve_target_live_idx((int)live_idx, -1);
	if (*target_idx < 0)
		return 0;
	forge_ai_spawn_net_apply(*target_idx, (uint32_t)variant_hash, (uint32_t)weapon_hash, (int)(int16_t)team, (int)count,
		(int)alive, (int)delay, (int)total, gametypes, (int)detached, (int)spawn_effect);
	return 1;
}

/* an AI spawn's GOAL (forge_ai_spawn_entry.goal*): a packet of its own, so a
peer of before reads its !FA: as ever */
static int forge_ai_goal_packet(int32_t live_idx, char *msg, size_t msg_size)
{
	struct forge_ai_spawn_entry const *entry = NULL;
	uint32_t variant_hash = 0, weapon_hash = 0;

	forge_ai_spawn_net_settings(live_idx, &variant_hash, &weapon_hash, &entry);
	if (!entry)
		return 0;
	/* (ALERT TIME last: a peer of before reads the six it knows) */
	snprintf(msg, msg_size, "!FJ:%X:%X:%X:%X:%X:%X:%X", (unsigned int)live_idx, (unsigned int)entry->goal,
		(unsigned int)entry->goal_link, (unsigned int)entry->goal_who, (unsigned int)entry->goal_start,
		(unsigned int)entry->goal_follow, (unsigned int)entry->goal_alert);
	return 1;
}

static int forge_ai_goal_packet_apply(char const *text, int32_t *target_idx)
{
	unsigned int live_idx = 0, goal = 0, link = 0, who = 0, start = 0, follow = 0, alert = 0;
	int fields = sscanf(text + 4, "%X:%X:%X:%X:%X:%X:%X", &live_idx, &goal, &link, &who, &start, &follow, &alert);

	if (fields < 6)
		return 0;
	*target_idx = forge_resolve_target_live_idx((int)live_idx, -1);
	if (*target_idx < 0)
		return 0;
	forge_ai_spawn_goal_apply(*target_idx, (int)goal, (int)link, (int)who, (int)start, (int)follow,
		fields >= 7 ? (int)alert : -1);
	return 1;
}

/* (the host's: the AI is its own, so only a unit's appearing has to be told) */
void forge_network_send_spawn_effect(int effect, union real_point3d const *point)
{
	char msg[64];

	if (game_connection() != _game_connection_network_server)
		return;
	snprintf(msg, sizeof(msg), "!FE:%X:%.2f:%.2f:%.2f", (unsigned int)effect, point->x, point->y, point->z);
	forge_broadcast_packet_to_clients(msg, -1);
}

void forge_network_send_ai_spawn(int32_t live_idx)
{
	char msg[64];
	char goal[64];

	if (!forge_is_multiplayer_session() || !forge_ai_spawn_packet(live_idx, msg, sizeof(msg)) ||
		!forge_ai_goal_packet(live_idx, goal, sizeof(goal)))
	{
		return;
	}
	if (game_connection() == _game_connection_network_client)
	{
		/* (one the host has not answered for yet says so once it has) */
		if ((g_forge.live_instances[live_idx].pad_inst & 0x80u) == 0)
		{
			forge_send_packet_to_host(msg);
			forge_send_packet_to_host(goal);
		}
	}
	else if (game_connection() == _game_connection_network_server)
	{
		forge_broadcast_packet_to_clients(msg, -1);
		forge_broadcast_packet_to_clients(goal, -1);
	}
}

static long forge_find_live_object_by_abs_index(int obj_abs)
{
	if (obj_abs < 0 || !object_header_data)
		return NONE;
	if (obj_abs < object_header_data->count)
	{
		long cand;
		for (cand = data_next_index(object_header_data, NONE);
			 cand != NONE;
			 cand = data_next_index(object_header_data, cand))
		{
			if ((int)DATUM_INDEX_TO_ABSOLUTE_INDEX(cand) == obj_abs)
				return cand;
		}
	}
	return NONE;
}

static int32_t forge_resolve_target_live_idx(int live_idx, int obj_abs)
{
	int allow_client_relocate = (game_connection() == _game_connection_network_client) ? 1 : 0;

	if (g_forge.live_instance_count == 0)
		forge_init_map_scenario_entities();

	if (obj_abs >= 0 && obj_abs < FORGE_MAX_TRACKED_NET_OBJECTS)
	{
		int32_t mapped_idx = g_net_obj_live_index[obj_abs];
		if (mapped_idx >= 0 && mapped_idx < g_forge.live_instance_count && g_forge.live_instances[mapped_idx].active)
			return mapped_idx;
	}
	if (live_idx >= 0 && live_idx < g_forge.live_instance_count && g_forge.live_instances[live_idx].active)
		return live_idx;
	if (obj_abs >= 0)
	{
		long obj_idx = forge_find_live_object_by_abs_index(obj_abs);
		if (obj_idx != NONE && forge_object_is_network_shared(obj_idx))
		{
			int32_t adopted_idx = forge_3d_adopt_or_find_object_instance(obj_idx);
			if (adopted_idx >= 0)
			{
				if (allow_client_relocate &&
					live_idx >= 0 && live_idx < FORGE_MAX_LIVE_INSTANCES && adopted_idx != live_idx &&
					(live_idx >= g_forge.live_instance_count || !g_forge.live_instances[live_idx].active))
				{
					if (live_idx >= g_forge.live_instance_count)
					{
						fn_init_empty_live_slots(g_forge.live_instance_count, live_idx + 1);
						g_forge.live_instance_count = live_idx + 1;
					}
					g_forge.live_instances[live_idx] = g_forge.live_instances[adopted_idx];
					fn_init_empty_live_slots(adopted_idx, adopted_idx + 1);
					adopted_idx = live_idx;
				}
				if (obj_abs < FORGE_MAX_TRACKED_NET_OBJECTS)
					g_net_obj_live_index[obj_abs] = adopted_idx;
				return adopted_idx;
			}
		}
	}
	if (live_idx >= 0 && live_idx < g_forge.live_instance_count && g_forge.live_instances[live_idx].active)
		return live_idx;
	return -1;
}

/* Firefight markers look alike, and a dropship route's points are told apart by
their usage alone: a host's spawn links only to the one it was asked for */
static int forge_spawn_usage_matches(struct forge_live_instance const *cand, int16_t team_designator)
{
	return cand->group_tag != 'ffsp' || cand->team_designator == team_designator;
}

static void forge_client_configure_linked_object(int32_t live_idx, long obj_idx, int is_held)
{
	struct object_datum *obj;
	struct forge_live_instance const *inst = NULL;

	if (obj_idx == NONE)
		return;

	if (live_idx >= 0 && live_idx < g_forge.live_instance_count && g_forge.live_instances[live_idx].active)
		inst = &g_forge.live_instances[live_idx];

	object_set_automatic_deactivation(obj_idx, FALSE);
	object_activate(obj_idx);

	obj = object_get(obj_idx);
	if (obj)
	{
		int is_phased = (inst && inst->physics_mode == _forge_physics_phased) ? 1 : 0;
		int is_fixed = (inst && inst->physics_mode == _forge_physics_fixed) ? 1 : 0;
		forge_net_apply_linked_physics_flags(
			&obj->object.flags,
			inst ? inst->physics_mode : 0,
			is_held,
			(inst && inst->no_collision) ? 1 : 0);
		if (TEST_FLAG(_object_mask_unit, obj->object.type))
		{
			if (is_held || is_phased || is_fixed)
				SET_FLAG(obj->object.flags, _object_at_rest_bit, TRUE);
			else
				SET_FLAG(obj->object.flags, _object_at_rest_bit, FALSE);
			unit_set_enterable_by_player(obj_idx, TRUE);
			unit_set_controllable(obj_idx, TRUE);
		}
		else if (!is_held && !is_phased && !is_fixed)
		{
			SET_FLAG(obj->object.flags, _object_at_rest_bit, FALSE);
		}
		else
		{
			SET_FLAG(obj->object.flags, _object_at_rest_bit, TRUE);
		}
	}

	if (live_idx >= 0 && live_idx < g_forge.live_instance_count && g_forge.live_instances[live_idx].active)
	{
		g_forge.live_instances[live_idx].object_index = obj_idx;
		if (g_forge.grabbed_live_index == live_idx)
			g_forge.grabbed_object_index = obj_idx;
		if (g_forge.live_instances[live_idx].group_tag == FORGE_GROUP_AI_SPAWN)
			forge_ai_preview_protect(obj_idx);
	}
}

static void forge_client_handle_host_spawn(
	int host_live_idx,
	uint32_t hash,
	int obj_abs,
	int weap0_abs,
	int host_is_held,
	float x, float y, float z,
	float yaw, float pitch, float roll,
	int16_t team_designator)
{
	struct forge_catalog_entry const *ce = forge_find_catalog_entry_by_hash(hash);
	uint32_t actual_grp;
	long def_idx = NONE;
	long weap0_def_idx = NONE;
	int32_t match_idx = -1;
	int matched_client_unlinked = 0;
	int matched_existing = 0;
	/* (a spawn this machine placed: the host has only its defaults) */
	int link_ai_settings = 0;
	int is_net_obj;
	int i;

	if (!fn_finite_coord(x) || !fn_finite_coord(y) || !fn_finite_coord(z) ||
		!fn_finite_coord(yaw) || !fn_finite_coord(pitch) || !fn_finite_coord(roll))
	{
		return;
	}

	if (!ce)
	{
		platform_log("Forge: the host placed a tag this machine has not got (hash %08X): it is not shown",
			(unsigned int)hash);
		return;
	}

	/* Ensure default scenario entities (spawns, flags, teleporters) are initialized at indices 0..N-1
	 * before inserting any host-replicated objects, even if !FH: arrives on Frame 0 before forge_3d_update()! */
	if (g_forge.live_instance_count == 0)
		forge_init_map_scenario_entities();

	actual_grp = ce->group_tag;
	if (ce->group_tag != 'spwn' && ce->group_tag != 'tele' && ce->group_tag != 'flag' && ce->group_tag != 'ffsp' &&
		ce->group_tag != FORGE_GROUP_AI_SPAWN)
	{
		/* Fault in external Xbox campaign tags or .ocetags packages on the client before object creation! */
		def_idx = forge_resolve_engine_tag(ce->group_tag, ce->tag_path, &actual_grp);
	}

	/* Only units and items share lower-1024 obj_abs indices across the network (network_objects.c).
	 * Non-networked objects (scen, mach, lifi) are spawned locally on each machine at independent indices. */
	is_net_obj = (actual_grp == 'vehi' || actual_grp == 'weap' || actual_grp == 'eqip' ||
				  actual_grp == 'bipd' || ce->group_tag == 'actv');
	if (!is_net_obj)
	{
		obj_abs = -1;
		weap0_abs = -1;
	}

	if (is_net_obj && obj_abs >= 0 && obj_abs < FORGE_MAX_TRACKED_NET_OBJECTS)
	{
		if (def_idx != NONE)
			g_net_obj_def_index[obj_abs] = def_idx;
		g_net_obj_is_held[obj_abs] = host_is_held ? 1 : 0;
	}

	if (is_net_obj && weap0_abs >= 0 && weap0_abs < FORGE_MAX_TRACKED_NET_OBJECTS && def_idx != NONE && actual_grp == 'vehi')
	{
		struct unit_definition const *udef = (struct unit_definition const *)tag_get('unit', def_idx);
		if (udef && udef->unit.initial_weapons.count > 0 && udef->unit.initial_weapons.address)
		{
			struct tag_reference const *iw_ref = (struct tag_reference const *)udef->unit.initial_weapons.address;
			if (iw_ref->index != NONE)
			{
				weap0_def_idx = iw_ref->index;
				g_net_obj_def_index[weap0_abs] = weap0_def_idx;
			}
		}
	}

	/* 1. If the Client is currently holding a locally-created unlinked instance (pad_inst & 0x80) of this tag, match it first */
	if (g_forge.grabbed_live_index >= 0 && g_forge.grabbed_live_index < g_forge.live_instance_count)
	{
		struct forge_live_instance const *cand = &g_forge.live_instances[g_forge.grabbed_live_index];
		if (cand->active && !cand->is_default_scenario_object &&
			(cand->pad_inst & 0x80u) != 0 &&
			cand->group_tag == ce->group_tag && _stricmp(cand->tag_path, ce->tag_path) == 0 &&
			forge_spawn_usage_matches(cand, team_designator))
		{
			match_idx = g_forge.grabbed_live_index;
			matched_client_unlinked = 1;
		}
	}

	/* 2. Check if host_live_idx points to a locally-created unlinked instance of this tag */
	if (match_idx < 0 && host_live_idx >= 0 && host_live_idx < g_forge.live_instance_count)
	{
		struct forge_live_instance const *cand = &g_forge.live_instances[host_live_idx];
		if (cand->active && !cand->is_default_scenario_object &&
			(cand->pad_inst & 0x80u) != 0 &&
			cand->group_tag == ce->group_tag && _stricmp(cand->tag_path, ce->tag_path) == 0 &&
			forge_spawn_usage_matches(cand, team_designator))
		{
			match_idx = host_live_idx;
			matched_client_unlinked = 1;
		}
	}

	/* 3. Scan for any locally-created unlinked Client instance (pad_inst & 0x80) of this tag */
	if (match_idx < 0)
	{
		for (i = g_forge.live_instance_count - 1; i >= 0; i--)
		{
			struct forge_live_instance const *cand = &g_forge.live_instances[i];
			if (!cand->active || cand->is_default_scenario_object ||
				(cand->pad_inst & 0x80u) == 0)
				continue;
			if (cand->group_tag == ce->group_tag && _stricmp(cand->tag_path, ce->tag_path) == 0 &&
				forge_spawn_usage_matches(cand, team_designator))
			{
				match_idx = i;
				matched_client_unlinked = 1;
				break;
			}
		}
	}

	if (matched_client_unlinked && match_idx >= 0 && match_idx < g_forge.live_instance_count)
	{
		g_forge.live_instances[match_idx].pad_inst &= (uint8_t)~0x80u;
		link_ai_settings = g_forge.live_instances[match_idx].group_tag == FORGE_GROUP_AI_SPAWN;
		if (host_live_idx >= 0 && host_live_idx < FORGE_MAX_LIVE_INSTANCES && match_idx != host_live_idx)
		{
			if (host_live_idx >= g_forge.live_instance_count)
			{
				fn_init_empty_live_slots(g_forge.live_instance_count, host_live_idx + 1);
				g_forge.live_instance_count = host_live_idx + 1;
			}
			if (!g_forge.live_instances[host_live_idx].active)
			{
				g_forge.live_instances[host_live_idx] = g_forge.live_instances[match_idx];
				fn_init_empty_live_slots(match_idx, match_idx + 1);
				if (g_forge.grabbed_live_index == match_idx)
					g_forge.grabbed_live_index = host_live_idx;
				if (g_forge.hovered_live_index == match_idx)
					g_forge.hovered_live_index = host_live_idx;
				forge_3d_history_remap(match_idx, host_live_idx);
				match_idx = host_live_idx;
			}
		}
		if (link_ai_settings)
			forge_network_send_ai_spawn(match_idx);
	}

	/* 4. Check if already linked to obj_abs, at host_live_idx, or at the exact position */
	if (match_idx < 0)
	{
		long existing_obj = is_net_obj ? forge_find_live_object_by_abs_index(obj_abs) : NONE;
		if (is_net_obj && obj_abs >= 0 && obj_abs < FORGE_MAX_TRACKED_NET_OBJECTS)
		{
			int32_t mapped = g_net_obj_live_index[obj_abs];
			if (mapped >= 0 && mapped < g_forge.live_instance_count)
			{
				struct forge_live_instance const *cand = &g_forge.live_instances[mapped];
				if (cand->active && !cand->is_default_scenario_object &&
					cand->group_tag == ce->group_tag && _stricmp(cand->tag_path, ce->tag_path) == 0)
				{
					match_idx = mapped;
					matched_existing = 1;
				}
			}
		}
		if (match_idx < 0 && existing_obj != NONE)
		{
			for (i = g_forge.live_instance_count - 1; i >= 0; i--)
			{
				struct forge_live_instance const *cand = &g_forge.live_instances[i];
				if (cand->active && !cand->is_default_scenario_object && cand->object_index == existing_obj)
				{
					match_idx = i;
					matched_existing = 1;
					break;
				}
			}
		}
		if (match_idx < 0 && host_live_idx >= 0 && host_live_idx < g_forge.live_instance_count)
		{
			struct forge_live_instance const *cand = &g_forge.live_instances[host_live_idx];
			if (cand->active && !cand->is_default_scenario_object &&
				cand->group_tag == ce->group_tag && _stricmp(cand->tag_path, ce->tag_path) == 0)
			{
				match_idx = host_live_idx;
				matched_existing = 1;
			}
		}
		if (match_idx < 0)
		{
			for (i = g_forge.live_instance_count - 1; i >= 0; i--)
			{
				struct forge_live_instance const *cand = &g_forge.live_instances[i];
				float dx, dy, dz;
				if (!cand->active || cand->is_default_scenario_object)
					continue;
				if (is_net_obj && cand->object_index != NONE)
					continue;
				if (cand->group_tag != ce->group_tag || _stricmp(cand->tag_path, ce->tag_path) != 0)
					continue;
				dx = cand->x - x;
				dy = cand->y - y;
				dz = cand->z - z;
				if (dx * dx + dy * dy + dz * dz < 0.04f)
				{
					match_idx = i;
					matched_existing = 1;
					break;
				}
			}
		}
	}

	if (match_idx < 0)
	{
		match_idx = forge_3d_spawn_object_at_slot(
			host_live_idx,
			ce->group_tag,
			ce->tag_path,
			ce->source_cache_id,
			x, y, z,
			yaw, pitch, roll,
			team_designator,
			0);
	}
	else if (matched_existing && match_idx != g_forge.grabbed_live_index)
	{
		forge_3d_move_instance_ext(
			match_idx,
			x, y, z,
			yaw, pitch, roll,
			host_is_held,
			0);
	}

	if (is_net_obj && obj_abs >= 0 && obj_abs < FORGE_MAX_TRACKED_NET_OBJECTS)
	{
		long existing_obj;
		int effective_held = host_is_held;

		if (match_idx >= 0)
		{
			int k;
			for (k = 0; k < FORGE_MAX_TRACKED_NET_OBJECTS; k++)
			{
				if (g_net_obj_live_index[k] == match_idx)
					g_net_obj_live_index[k] = -1;
			}
			g_net_obj_live_index[obj_abs] = match_idx;
			if (matched_client_unlinked)
			{
				effective_held = (g_forge.grabbed_live_index == match_idx) ? 1 : 0;
				g_net_obj_is_held[obj_abs] = (uint8_t)effective_held;
			}
		}

		/* If _distributed_message_object_changes arrived BEFORE !FH:, replay deferred creation now! */
		existing_obj = forge_find_live_object_by_abs_index(obj_abs);
		if (existing_obj == NONE && g_net_obj_has_deferred_create[obj_abs] && def_idx != NONE)
		{
			struct forge_distributed_object_change re_change = g_net_obj_deferred_create[obj_abs];
			g_net_obj_has_deferred_create[obj_abs] = 0;
			re_change.definition_index = def_idx;
			orig_network_objects_handle_changes(&re_change, 1);
			existing_obj = forge_find_live_object_by_abs_index(obj_abs);
		}

		if (weap0_abs >= 0 && weap0_abs < FORGE_MAX_TRACKED_NET_OBJECTS &&
			forge_find_live_object_by_abs_index(weap0_abs) == NONE &&
			g_net_obj_has_deferred_create[weap0_abs] && weap0_def_idx != NONE)
		{
			struct forge_distributed_object_change re_weap = g_net_obj_deferred_create[weap0_abs];
			g_net_obj_has_deferred_create[weap0_abs] = 0;
			re_weap.definition_index = weap0_def_idx;
			orig_network_objects_handle_changes(&re_weap, 1);
		}

		if (existing_obj != NONE && match_idx >= 0 && match_idx < g_forge.live_instance_count)
		{
			forge_client_configure_linked_object(match_idx, existing_obj, effective_held);
			if (matched_client_unlinked)
			{
				struct forge_live_instance const *inst = &g_forge.live_instances[match_idx];
				forge_3d_move_instance_ext(
					match_idx,
					inst->x, inst->y, inst->z,
					inst->yaw, inst->pitch, inst->roll,
					effective_held,
					0);
				forge_network_send_transform_ext(
					match_idx,
					existing_obj,
					inst->x, inst->y, inst->z,
					inst->yaw, inst->pitch, inst->roll,
					effective_held,
					1);
			}
		}
	}
	else if (matched_client_unlinked && match_idx >= 0 && match_idx < g_forge.live_instance_count)
	{
		/* Non-networked object (scen, mach, lifi, ctrl, spwn, tele, flag, ffsp) spawned by Client and now linked to host_live_idx:
		 * immediately send Client's current held/placed transform so Host updates from initial spawn position! */
		struct forge_live_instance const *inst = &g_forge.live_instances[match_idx];
		int effective_held = (g_forge.grabbed_live_index == match_idx) ? 1 : 0;
		forge_network_send_transform_ext(
			match_idx,
			inst->object_index,
			inst->x, inst->y, inst->z,
			inst->yaw, inst->pitch, inst->roll,
			effective_held,
			1);
	}
}

int forge_network_intercept_chat_packet(long machine_index, char const *text, int is_from_client_to_host)
{
	if (!text || text[0] != '!' || text[1] != 'F')
		return 0;

	if (openforge_test_mode_active())
		return 1;

	if (!g_forge_session_enabled)
	{
		/* Never allow a client packet to activate Forge on a non-Forge host or offline session. */
		if (is_from_client_to_host || game_connection() != _game_connection_network_client)
			return 1;
		g_forge_session_enabled = 1;
		forge_runtime_init();
	}

	if (is_from_client_to_host &&
		game_connection() == _game_connection_network_server)
	{
		int rkind;
		if (machine_index < 0 || machine_index >= FORGE_MAX_CLIENT_MACHINES)
			return 1;
		rkind = forge_net_packet_rate_kind(text);
		if (!forge_net_rate_limit_allow(&g_host_machine_rates[machine_index], (uint32_t)system_milliseconds(), rkind))
			return 1;
	}

	/* 1. Per-Player Monitor Mode & 3D Flight State (!FT:) */
	if (strncmp(text, "!FP:", 4) == 0)
	{
		int remote_packs = 0;
		unsigned int remote_hash = 0;
		if (sscanf(text + 4, "%d:%x", &remote_packs, &remote_hash) == 2 &&
			(remote_packs != 0 || remote_hash != 0u))
		{
			platform_log("OpenForge network: peer requires external asset pack (%d:%08X); P2P tag streaming is disabled",
				remote_packs, remote_hash);
			forge_set_status("Missing Asset Pack (P2P tag streaming disabled)");
			if (is_from_client_to_host && game_connection() == _game_connection_network_server)
				forge_send_packet_to_machine(machine_index, "!FP:ERR:MISSING_PACK");
		}
		return 1;
	}
	if (strncmp(text, "!FT:", 4) == 0)
	{
		int p_abs = -1, is_mon = 0, yaw_cr = 0, pitch_cr = 0, avatar_id = 0;
		float x = 0.0f, y = 0.0f, z = 0.0f;
		if (sscanf(text + 4, "%d:%d:%f:%f:%f:%d:%d:%d", &p_abs, &is_mon, &x, &y, &z, &yaw_cr, &pitch_cr, &avatar_id) >= 7 &&
			fn_finite_coord(x) && fn_finite_coord(y) && fn_finite_coord(z))
		{
			if (avatar_id < 0 || avatar_id >= NUMBER_OF_FORGE_MONITOR_AVATARS)
				avatar_id = 0;
			if (is_from_client_to_host && game_connection() == _game_connection_network_server)
			{
				/* Verify or resolve the player index belonging to this client machine */
				int resolved = -1;
				if (p_abs >= 0 && p_abs < 128 && distributed_machine_has_player(machine_index, (short)p_abs))
				{
					resolved = p_abs;
				}
				else
				{
					short cand;
					for (cand = 0; cand < 16; cand++)
					{
						if (distributed_machine_has_player(machine_index, cand))
						{
							resolved = (int)cand;
							break;
						}
					}
				}
				if (resolved >= 0 && resolved < 128)
				{
					char relay[64];
					if (!is_mon && machine_index >= 0 && machine_index < FORGE_MAX_CLIENT_MACHINES)
						fn_release_grab_leases_for_owner(OF_GRAB_OWNER_CLIENT(machine_index), machine_index);
					forge_set_player_monitor_avatar(resolved, avatar_id);
					forge_apply_host_player_monitor_state(
						resolved,
						is_mon,
						x, y, z,
						(float)yaw_cr / 100.0f,
						(float)pitch_cr / 100.0f);
					snprintf(
						relay,
						sizeof(relay),
						"!FT:%d:%d:%.2f:%.2f:%.2f:%d:%d:%d",
						resolved,
						is_mon ? 1 : 0,
						x, y, z,
						yaw_cr,
						pitch_cr,
						avatar_id);
					forge_broadcast_packet_to_clients(relay, machine_index);
				}
			}
			else if (!is_from_client_to_host && game_connection() == _game_connection_network_client)
			{
				if (p_abs >= 0 && p_abs < 128 && p_abs != forge_get_local_player_abs_index())
				{
					forge_set_player_monitor_avatar(p_abs, avatar_id);
					forge_apply_host_player_monitor_state(
						p_abs,
						is_mon,
						x, y, z,
						(float)yaw_cr / 100.0f,
						(float)pitch_cr / 100.0f);
				}
			}
		}
		return 1;
	}

	/* A spawned unit's effect, from the host */
	if (strncmp(text, "!FE:", 4) == 0)
	{
		if (!is_from_client_to_host && game_connection() == _game_connection_network_client)
		{
			unsigned int effect = 0;
			union real_point3d point;

			if (sscanf(text + 4, "%X:%f:%f:%f", &effect, &point.x, &point.y, &point.z) == 4 &&
				fn_finite_coord(point.x) && fn_finite_coord(point.y) && fn_finite_coord(point.z))
			{
				forge_ai_spawn_effect_play((int)effect, &point);
			}
		}
		return 1;
	}

	/* (the map's general settings: openforge_map_settings.c) */
	if (forge_map_settings_net_receive(text, is_from_client_to_host))
		return 1;

	/* 2. Client Full-State Sync Request (!FQ) */
	if (strncmp(text, "!FQ", 3) == 0)
	{
		if (is_from_client_to_host && game_connection() == _game_connection_network_server)
		{
			if (machine_index >= 0 && machine_index < FORGE_MAX_CLIENT_MACHINES)
			{
				unsigned long now = system_milliseconds();
				if (g_host_machine_last_fq_ms[machine_index] != 0 &&
					(now - g_host_machine_last_fq_ms[machine_index]) < 2000UL)
				{
					return 1;
				}
				g_host_machine_last_fq_ms[machine_index] = now;
				g_host_machine_known[machine_index] = 1;
				g_host_machine_sync_cursor[machine_index] = 0;
				g_host_machine_mon_synced[machine_index] = 0;
			}
			forge_map_settings_net_send_all(machine_index);
		}
		return 1;
	}

	/* 3. Client -> Host Packets (!FS:, !FM:, !FD:, !FXP:, !FU:, !FL:, !FG:) */
	if (is_from_client_to_host && game_connection() == _game_connection_network_server)
	{
		if (!forge_net_client_edit_allowed(openforge_net_get_machine_perm((int)machine_index), s_host_only_delete_bake, text))
		{
			if (!fn_machine_can_build(machine_index))
				fn_send_nack(machine_index, -1, 1);
			else
				fn_send_nack(machine_index, -1, s_host_only_delete_bake ? 4 : 1);
			return 1;
		}
		if (strncmp(text, "!FG:", 4) == 0)
		{
			int live_idx = -1, acq = 0;
			if (sscanf(text + 4, "%d:%d", &live_idx, &acq) == 2)
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, -1);
				if (target_idx >= 0)
				{
					struct forge_live_instance *inst = &g_forge.live_instances[target_idx];
					if (inst->locked)
					{
						char fl[48];
						fn_send_nack(machine_index, target_idx, 2);
						snprintf(fl, sizeof(fl), "!FL:%d:1", (int)target_idx);
						forge_send_packet_to_machine(machine_index, fl);
					}
					else if (acq)
					{
						if (inst->net_grab_owner != OF_GRAB_OWNER_NONE &&
							inst->net_grab_owner != OF_GRAB_OWNER_CLIENT(machine_index))
						{
							char fg[48];
							fn_send_nack(machine_index, target_idx, 3);
							snprintf(fg, sizeof(fg), "!FG:%d:%d", (int)target_idx, (int)inst->net_grab_owner);
							forge_send_packet_to_machine(machine_index, fg);
						}
						else
						{
							char fg[48];
							inst->net_grab_owner = OF_GRAB_OWNER_CLIENT(machine_index);
							inst->net_grab_ms = system_milliseconds();
							inst->net_edit_seq++;
							snprintf(fg, sizeof(fg), "!FG:%d:%d", (int)target_idx, (int)inst->net_grab_owner);
							forge_broadcast_packet_to_clients(fg, machine_index);
						}
					}
					else if (inst->net_grab_owner == OF_GRAB_OWNER_CLIENT(machine_index))
					{
						char fg[48];
						inst->net_grab_owner = OF_GRAB_OWNER_NONE;
						inst->net_grab_ms = 0u;
						inst->net_edit_seq++;
						snprintf(fg, sizeof(fg), "!FG:%d:0", (int)target_idx);
						forge_broadcast_packet_to_clients(fg, machine_index);
					}
				}
			}
			return 1;
		}
		if (strncmp(text, "!FA:", 4) == 0)
		{
			unsigned int pre_idx = 0;
			int32_t pre_target;
			if (sscanf(text + 4, "%X", &pre_idx) != 1)
				return 1;
			pre_target = forge_resolve_target_live_idx((int)pre_idx, -1);
			if (pre_target < 0 || !fn_host_check_edit_auth(machine_index, pre_target))
				return 1;
			{
				int32_t target_idx = -1;
				if (forge_ai_spawn_packet_apply(text, &target_idx))
				{
					char relay[64];
					if (forge_ai_spawn_packet(target_idx, relay, sizeof(relay)))
						forge_broadcast_packet_to_clients(relay, machine_index);
				}
			}
			return 1;
		}
		else if (strncmp(text, "!FJ:", 4) == 0)
		{
			unsigned int pre_idx = 0;
			int32_t pre_target;
			if (sscanf(text + 4, "%X", &pre_idx) != 1)
				return 1;
			pre_target = forge_resolve_target_live_idx((int)pre_idx, -1);
			if (pre_target < 0 || !fn_host_check_edit_auth(machine_index, pre_target))
				return 1;
			{
				int32_t target_idx = -1;
				if (forge_ai_goal_packet_apply(text, &target_idx))
				{
					char relay[64];
					if (forge_ai_goal_packet(target_idx, relay, sizeof(relay)))
						forge_broadcast_packet_to_clients(relay, machine_index);
				}
			}
			return 1;
		}
		else if (strncmp(text, "!FV:", 4) == 0)
		{
			int live_idx = -1, on = 0;
			if (sscanf(text + 4, "%d:%d", &live_idx, &on) == 2)
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, -1);
				if (target_idx >= 0 && fn_host_check_edit_auth(machine_index, target_idx))
				{
					char relay[64];
					forge_3d_always_spawn_apply(target_idx, on);
					snprintf(relay, sizeof(relay), "!FV:%d:%d", (int)target_idx, on ? 1 : 0);
					forge_broadcast_packet_to_clients(relay, machine_index);
				}
			}
			return 1;
		}
		else if (strncmp(text, "!FW:", 4) == 0)
		{
			int pre_idx = -1;
			if (sscanf(text + 4, "%d", &pre_idx) == 1)
			{
				int32_t pre_target = forge_resolve_target_live_idx(pre_idx, -1);
				if (pre_target < 0 || !fn_host_check_edit_auth(machine_index, pre_target))
					return 1;
			}
			{
				/* (a volume's settings, from a client: applied and passed on) */
				int32_t target_idx = forge_volume_packet_apply(text, forge_volume_resolve);
				char relay[64];
				if (target_idx >= 0 && forge_volume_packet(target_idx, relay, sizeof(relay)))
					forge_broadcast_packet_to_clients(relay, machine_index);
			}
			return 1;
		}
		else if (strncmp(text, "!FN:", 4) == 0)
		{
			int live_idx = -1, on = 0;
			if (sscanf(text + 4, "%d:%d", &live_idx, &on) == 2)
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, -1);
				if (target_idx >= 0 && fn_host_check_edit_auth(machine_index, target_idx))
				{
					char relay[64];
					forge_3d_no_damage_apply(target_idx, on);
					snprintf(relay, sizeof(relay), "!FN:%d:%d", (int)target_idx, on ? 1 : 0);
					forge_broadcast_packet_to_clients(relay, machine_index);
				}
			}
			return 1;
		}
		else if (strncmp(text, "!FK:", 4) == 0)
		{
			int live_idx = -1, on = 0;
			if (sscanf(text + 4, "%d:%d", &live_idx, &on) == 2)
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, -1);
				if (target_idx >= 0 && fn_host_check_edit_auth(machine_index, target_idx))
				{
					char relay[64];
					forge_3d_no_collision_apply(target_idx, on);
					snprintf(relay, sizeof(relay), "!FK:%d:%d", (int)target_idx, on ? 1 : 0);
					forge_broadcast_packet_to_clients(relay, machine_index);
				}
			}
			return 1;
		}
		else if (strncmp(text, "!FC:", 4) == 0)
		{
			int live_idx = -1, on = 0;
			if (sscanf(text + 4, "%d:%d", &live_idx, &on) == 2)
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, -1);
				if (target_idx >= 0 && fn_host_check_edit_auth(machine_index, target_idx))
				{
					char relay[64];
					forge_3d_closed_door_apply(target_idx, on);
					snprintf(relay, sizeof(relay), "!FC:%d:%d", (int)target_idx, on ? 1 : 0);
					forge_broadcast_packet_to_clients(relay, machine_index);
				}
			}
			return 1;
		}
		else if (strncmp(text, "!FZ:", 4) == 0)
		{
			int live_idx = -1, thousandths = 1000;
			if (sscanf(text + 4, "%d:%d", &live_idx, &thousandths) == 2)
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, -1);
				if (target_idx >= 0 && fn_host_check_edit_auth(machine_index, target_idx))
				{
					char relay[64];
					float clamped_s;
					int clamped_t;

					forge_3d_scale_apply(target_idx, (float)thousandths / 1000.0f);
					clamped_s = (g_forge.live_instances[target_idx].scale > 0.0f) ? g_forge.live_instances[target_idx].scale : 1.0f;
					clamped_t = (int)(clamped_s * 1000.0f + 0.5f);
					snprintf(relay, sizeof(relay), "!FZ:%d:%d", (int)target_idx, clamped_t);
					forge_broadcast_packet_to_clients(relay, machine_index);
				}
			}
			return 1;
		}
		else if (strncmp(text, "!FU:", 4) == 0)
		{
			int live_idx = -1, usage = 0;
			if (sscanf(text + 4, "%d:%d", &live_idx, &usage) == 2)
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, -1);
				if (target_idx >= 0 && fn_host_check_edit_auth(machine_index, target_idx))
				{
					char relay[64];
					forge_3d_marker_usage_apply(target_idx, (int16_t)usage);
					snprintf(relay, sizeof(relay), "!FU:%d:%d", (int)target_idx, usage);
					forge_broadcast_packet_to_clients(relay, machine_index);
				}
			}
			return 1;
		}
		else if (strncmp(text, "!FXP:", 5) == 0)
		{
			unsigned int live_idx_u = 0, gflags = 0x0FFFu, pmode = 0, gid = 0;
			int team = -1, rsec = 0;
			if (sscanf(text + 5, "%X:%d:%X:%u:%d:%u", &live_idx_u, &team, &gflags, &pmode, &rsec, &gid) == 6)
			{
				int32_t target_idx = forge_resolve_target_live_idx((int)live_idx_u, -1);
				if (target_idx >= 0 && fn_host_check_edit_auth(machine_index, target_idx))
				{
					struct forge_live_instance *inst = &g_forge.live_instances[target_idx];
					char relay[64];
					if (team < -1) team = -1;
					if (team > 15) team = 15;
					if (pmode >= NUMBER_OF_FORGE_PHYSICS_MODES) pmode = _forge_physics_normal;
					if (rsec < 0) rsec = 0;
					if (rsec > 600) rsec = 600;
					if (gid > FORGE_MAX_WELD_GROUPS) gid = 0;
					inst->team_designator = (int16_t)team;
					inst->gametype_flags = (uint16_t)gflags;
					inst->respawn_timer_sec = (int16_t)rsec;
					if (!inst->is_ai_unit && !inst->is_default_scenario_object &&
						inst->edit_entry_index >= 0 &&
						inst->edit_entry_index < g_forge.edit_state.placed_object_count)
					{
						g_forge.edit_state.placed_objects[inst->edit_entry_index].gametype_flags = (uint16_t)gflags;
						g_forge.edit_state.placed_objects[inst->edit_entry_index].respawn_timer_sec = (int16_t)rsec;
					}
					else if (inst->is_default_scenario_object &&
						inst->edit_entry_index >= 0 &&
						inst->edit_entry_index < g_forge.edit_state.default_edit_count)
					{
						g_forge.edit_state.default_edits[inst->edit_entry_index].gametype_flags = (uint16_t)gflags;
						g_forge.edit_state.default_edits[inst->edit_entry_index].respawn_timer_sec = (int16_t)rsec;
					}
					forge_3d_physics_mode_apply(target_idx, (uint8_t)pmode);
					forge_3d_weld_group_apply(target_idx, (uint8_t)gid);
					forge_format_props_packet(relay, sizeof(relay), target_idx, inst);
					forge_broadcast_packet_to_clients(relay, machine_index);
				}
			}
			return 1;
		}
		else if (strncmp(text, "!FL:", 4) == 0)
		{
			int live_idx = -1, on = 0;
			if (sscanf(text + 4, "%d:%d", &live_idx, &on) == 2)
			{
				if (!fn_machine_can_delete_or_lock(machine_index))
				{
					fn_send_nack(machine_index, live_idx, s_host_only_delete_bake ? 4 : 1);
					return 1;
				}
				{
					int32_t target_idx = forge_resolve_target_live_idx(live_idx, -1);
					if (target_idx >= 0)
					{
						char relay[64];
						int prev_owner = (int)g_forge.live_instances[target_idx].net_grab_owner;
						if (on && OF_GRAB_OWNER_IS_CLIENT(prev_owner) &&
							OF_GRAB_OWNER_CLIENT_IDX(prev_owner) != machine_index)
						{
							fn_send_nack_force(OF_GRAB_OWNER_CLIENT_IDX(prev_owner), target_idx, 2);
						}
						openforge_3d_set_locked(target_idx, on, 0);
						g_forge.live_instances[target_idx].net_edit_seq++;
						if (on)
						{
							g_forge.live_instances[target_idx].net_grab_owner = OF_GRAB_OWNER_NONE;
							g_forge.live_instances[target_idx].net_grab_ms = 0u;
						}
						snprintf(relay, sizeof(relay), "!FL:%d:%d", (int)target_idx, on ? 1 : 0);
						forge_broadcast_packet_to_clients(relay, machine_index);
					}
				}
			}
			return 1;
		}
		else if (strncmp(text, "!FS:", 4) == 0)
		{
			unsigned int hash = 0;
			float x = 0.0f, y = 0.0f, z = 0.0f;
			int yaw_cr = 0, pitch_cr = 0, roll_cr = 0, team = 0;
			if (machine_index >= 0 && machine_index < FORGE_MAX_CLIENT_MACHINES)
			{
				unsigned long now = system_milliseconds();
				if (g_host_machine_fs_window_ms[machine_index] == 0 ||
					(now - g_host_machine_fs_window_ms[machine_index]) >= 1000UL)
				{
					g_host_machine_fs_window_ms[machine_index] = now;
					g_host_machine_fs_count[machine_index] = 0;
				}
				if (++g_host_machine_fs_count[machine_index] > 10)
					return 1;
			}
			if (sscanf(text + 4, "%X:%f:%f:%f:%d:%d:%d:%d", &hash, &x, &y, &z, &yaw_cr, &pitch_cr, &roll_cr, &team) == 8 &&
				forge_net_coords_valid(x, y, z, yaw_cr, pitch_cr, roll_cr))
			{
				struct forge_catalog_entry const *ce = forge_find_catalog_entry_by_hash(hash);
				if (ce)
				{
					/* Host spawns authoritatively and broadcasts !FH: to all Clients (broadcast_net = 1) */
					forge_3d_spawn_object_at(
						ce->group_tag,
						ce->tag_path,
						ce->source_cache_id,
						x, y, z,
						(float)yaw_cr / 100.0f,
						(float)pitch_cr / 100.0f,
						(float)roll_cr / 100.0f,
						(int16_t)team,
						1);
				}
			}
			return 1;
		}
		else if (strncmp(text, "!FM:", 4) == 0)
		{
			int live_idx = -1, obj_abs = -1, yaw_cr = 0, pitch_cr = 0, roll_cr = 0, is_held = 0;
			float x = 0.0f, y = 0.0f, z = 0.0f;
			int n = sscanf(text + 4, "%d:%d:%f:%f:%f:%d:%d:%d:%d", &live_idx, &obj_abs, &x, &y, &z, &yaw_cr, &pitch_cr, &roll_cr, &is_held);
			if (n >= 8 && forge_net_coords_valid(x, y, z, yaw_cr, pitch_cr, roll_cr))
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, obj_abs);
				if (target_idx >= 0)
				{
					if (!fn_host_check_edit_auth(machine_index, target_idx))
					{
						fn_host_resync_transform_to_machine(machine_index, target_idx);
					}
					else
					{
						char relay[64];
						int host_obj_abs = obj_abs;
						int8_t prev_owner = g_forge.live_instances[target_idx].net_grab_owner;
						int8_t new_owner = (n >= 9 && is_held) ? (int8_t)OF_GRAB_OWNER_CLIENT(machine_index) : (int8_t)OF_GRAB_OWNER_NONE;
						if (host_obj_abs < 0 &&
							g_forge.live_instances[target_idx].object_index != NONE &&
							forge_object_is_network_shared(g_forge.live_instances[target_idx].object_index))
						{
							host_obj_abs = (int)DATUM_INDEX_TO_ABSOLUTE_INDEX(g_forge.live_instances[target_idx].object_index);
						}
						if (host_obj_abs >= 0 && host_obj_abs < FORGE_MAX_TRACKED_NET_OBJECTS)
							g_net_obj_is_held[host_obj_abs] = (n >= 9 && is_held) ? 1 : 0;
						g_forge.live_instances[target_idx].net_grab_owner = new_owner;
						g_forge.live_instances[target_idx].net_grab_ms =
							(n >= 9 && is_held) ? system_milliseconds() : 0u;
						g_forge.live_instances[target_idx].net_edit_seq++;
						if (new_owner != prev_owner)
						{
							char fg[48];
							snprintf(fg, sizeof(fg), "!FG:%d:%d", (int)target_idx, (int)new_owner);
							forge_broadcast_packet_to_clients(fg, machine_index);
						}
						forge_3d_move_instance_ext(
							target_idx,
							x, y, z,
							(float)yaw_cr / 100.0f,
							(float)pitch_cr / 100.0f,
							(float)roll_cr / 100.0f,
							(n >= 9) ? is_held : 0,
							0);
						snprintf(
							relay,
							sizeof(relay),
							"!FM:%d:%d:%.2f:%.2f:%.2f:%d:%d:%d:%d",
							(int)target_idx,
							host_obj_abs,
							x, y, z,
							yaw_cr,
							pitch_cr,
							roll_cr,
							(n >= 9 && is_held) ? 1 : 0);
						forge_broadcast_packet_to_clients(relay, machine_index);
					}
				}
			}
			return 1;
		}
		else if (strncmp(text, "!FD:", 4) == 0)
		{
			int live_idx = -1, obj_abs = -1;
			if (sscanf(text + 4, "%d:%d", &live_idx, &obj_abs) >= 1)
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, obj_abs);
				if (!fn_machine_can_delete_or_lock(machine_index))
				{
					fn_send_nack(machine_index, target_idx >= 0 ? target_idx : live_idx, s_host_only_delete_bake ? 4 : 1);
					if (target_idx >= 0)
					{
						struct forge_live_instance const *inst = &g_forge.live_instances[target_idx];
						char fh[128];
						forge_format_host_spawn_packet(fh, sizeof(fh), target_idx, inst->group_tag, inst->tag_path,
							inst->object_index, inst->x, inst->y, inst->z, inst->yaw, inst->pitch, inst->roll,
							inst->team_designator);
						forge_send_packet_to_machine(machine_index, fh);
					}
					return 1;
				}
				if (target_idx >= 0)
				{
					if (!fn_host_check_edit_auth(machine_index, target_idx))
					{
						struct forge_live_instance const *inst = &g_forge.live_instances[target_idx];
						char fh[128];
						forge_format_host_spawn_packet(fh, sizeof(fh), target_idx, inst->group_tag, inst->tag_path,
							inst->object_index, inst->x, inst->y, inst->z, inst->yaw, inst->pitch, inst->roll,
							inst->team_designator);
						forge_send_packet_to_machine(machine_index, fh);
					}
					else
					{
						char relay[64];
						int host_obj_abs = obj_abs;
						int k;
						if (host_obj_abs < 0 &&
							g_forge.live_instances[target_idx].object_index != NONE &&
							forge_object_is_network_shared(g_forge.live_instances[target_idx].object_index))
						{
							host_obj_abs = (int)DATUM_INDEX_TO_ABSOLUTE_INDEX(g_forge.live_instances[target_idx].object_index);
						}
						for (k = 0; k < FORGE_MAX_TRACKED_NET_OBJECTS; k++)
						{
							if (g_net_obj_live_index[k] == target_idx)
							{
								g_net_obj_live_index[k] = -1;
								g_net_obj_is_held[k] = 0;
							}
						}
						if (host_obj_abs >= 0 && host_obj_abs < FORGE_MAX_TRACKED_NET_OBJECTS)
						{
							g_net_obj_live_index[host_obj_abs] = -1;
							g_net_obj_is_held[host_obj_abs] = 0;
						}
						forge_3d_delete_instance(target_idx, 0);
						snprintf(relay, sizeof(relay), "!FD:%d:%d", (int)target_idx, host_obj_abs);
						forge_broadcast_packet_to_clients(relay, machine_index);
					}
				}
			}
			return 1;
		}
	}
	/* 4. Host -> Client Packets (!FH:, !FM:, !FD:, !FU:) */
	else if (!is_from_client_to_host && game_connection() == _game_connection_network_client)
	{
		if (strncmp(text, "!FA:", 4) == 0)
		{
			int32_t target_idx = -1;

			forge_ai_spawn_packet_apply(text, &target_idx);
			return 1;
		}
		else if (strncmp(text, "!FJ:", 4) == 0)
		{
			int32_t target_idx = -1;

			forge_ai_goal_packet_apply(text, &target_idx);
			return 1;
		}
		else if (strncmp(text, "!FU:", 4) == 0)
		{
			int live_idx = -1, usage = 0;
			if (sscanf(text + 4, "%d:%d", &live_idx, &usage) == 2)
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, -1);
				if (target_idx >= 0)
					forge_3d_marker_usage_apply(target_idx, (int16_t)usage);
			}
			return 1;
		}
		else if (strncmp(text, "!FV:", 4) == 0)
		{
			int live_idx = -1, on = 0;
			if (sscanf(text + 4, "%d:%d", &live_idx, &on) == 2)
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, -1);
				if (target_idx >= 0)
					forge_3d_always_spawn_apply(target_idx, on);
			}
			return 1;
		}
		else if (strncmp(text, "!FZ:", 4) == 0)
		{
			int live_idx = -1, thousandths = 1000;
			if (sscanf(text + 4, "%d:%d", &live_idx, &thousandths) == 2)
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, -1);
				if (target_idx >= 0)
					forge_3d_scale_apply(target_idx, (float)thousandths / 1000.0f);
			}
			return 1;
		}
		else if (strncmp(text, "!FW:", 4) == 0)
		{
			forge_volume_packet_apply(text, forge_volume_resolve);
			return 1;
		}
		else if (strncmp(text, "!FN:", 4) == 0)
		{
			int live_idx = -1, on = 0;
			if (sscanf(text + 4, "%d:%d", &live_idx, &on) == 2)
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, -1);
				if (target_idx >= 0)
					forge_3d_no_damage_apply(target_idx, on);
			}
			return 1;
		}
		else if (strncmp(text, "!FK:", 4) == 0)
		{
			int live_idx = -1, on = 0;
			if (sscanf(text + 4, "%d:%d", &live_idx, &on) == 2)
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, -1);
				if (target_idx >= 0)
					forge_3d_no_collision_apply(target_idx, on);
			}
			return 1;
		}
		else if (strncmp(text, "!FC:", 4) == 0)
		{
			int live_idx = -1, on = 0;
			if (sscanf(text + 4, "%d:%d", &live_idx, &on) == 2)
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, -1);
				if (target_idx >= 0)
					forge_3d_closed_door_apply(target_idx, on);
			}
			return 1;
		}
		else if (strncmp(text, "!FH:", 4) == 0)
		{
			unsigned int live_idx_u = 0, hash = 0, obj_enc = 0;
			float x = 0.0f, y = 0.0f, z = 0.0f;
			int yaw_cr = 0, pitch_cr = 0, roll_cr = 0, team = 0;
			if (sscanf(
					text + 4,
					"%X:%X:%X:%f:%f:%f:%d:%d:%d:%d",
					&live_idx_u,
					&hash,
					&obj_enc,
					&x, &y, &z,
					&yaw_cr, &pitch_cr, &roll_cr,
					&team) == 10 &&
				forge_net_coords_valid(x, y, z, yaw_cr, pitch_cr, roll_cr))
			{
				unsigned int base_enc = obj_enc & 0x3FFFu;
				unsigned int weap0_enc = (obj_enc >> 14) & 0x3FFFu;
				int host_is_held = (obj_enc & (1u << 28)) ? 1 : 0;
				int obj_abs = (base_enc > 0) ? (int)(base_enc - 1) : -1;
				int weap0_abs = (weap0_enc > 0) ? (int)(weap0_enc - 1) : -1;
				forge_client_handle_host_spawn(
					(int)live_idx_u,
					(uint32_t)hash,
					obj_abs,
					weap0_abs,
					host_is_held,
					x, y, z,
					(float)yaw_cr / 100.0f,
					(float)pitch_cr / 100.0f,
					(float)roll_cr / 100.0f,
					(int16_t)team);
			}
			return 1;
		}
		else if (strncmp(text, "!FM:", 4) == 0)
		{
			int live_idx = -1, obj_abs = -1, yaw_cr = 0, pitch_cr = 0, roll_cr = 0, is_held = 0;
			float x = 0.0f, y = 0.0f, z = 0.0f;
			int n = sscanf(text + 4, "%d:%d:%f:%f:%f:%d:%d:%d:%d", &live_idx, &obj_abs, &x, &y, &z, &yaw_cr, &pitch_cr, &roll_cr, &is_held);
			if (n >= 8 && forge_net_coords_valid(x, y, z, yaw_cr, pitch_cr, roll_cr))
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, obj_abs);
				if (obj_abs >= 0 && obj_abs < FORGE_MAX_TRACKED_NET_OBJECTS)
					g_net_obj_is_held[obj_abs] = (n >= 9 && is_held) ? 1 : 0;
				if (target_idx >= 0 && target_idx != g_forge.grabbed_live_index)
				{
					forge_3d_move_instance_ext(
						target_idx,
						x, y, z,
						(float)yaw_cr / 100.0f,
						(float)pitch_cr / 100.0f,
						(float)roll_cr / 100.0f,
						(n >= 9) ? is_held : 0,
						0);
				}
			}
			return 1;
		}
		else if (strncmp(text, "!FG:", 4) == 0)
		{
			int live_idx = -1, owner_code = 0;
			if (sscanf(text + 4, "%d:%d", &live_idx, &owner_code) == 2)
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, -1);
				if (target_idx >= 0)
				{
					if (owner_code < OF_GRAB_OWNER_NONE || owner_code >= FORGE_MAX_CLIENT_MACHINES + 2)
						owner_code = OF_GRAB_OWNER_NONE;
					g_forge.live_instances[target_idx].net_grab_owner = (int8_t)owner_code;
					if (owner_code != OF_GRAB_OWNER_NONE && g_forge.grabbed_live_index == target_idx)
					{
						forge_3d_rollback_rejected_grab(target_idx);
						forge_set_status("Co-Op Grab Preempted by %s",
							owner_code == OF_GRAB_OWNER_HOST ? "Host" : "Peer");
					}
				}
			}
			return 1;
		}
		else if (strncmp(text, "!FNACK:", 7) == 0)
		{
			int live_idx = -1, reason = 0;
			if (sscanf(text + 7, "%d:%d", &live_idx, &reason) == 2)
			{
				static char const *const s_reasons[5] = {
					"Denied", "Viewer Permission", "Object Locked", "Owned by Peer", "Host-Only Delete"
				};
				int32_t target_idx = (live_idx >= 0) ? forge_resolve_target_live_idx(live_idx, -1) : -1;
				if (g_forge.grabbed_live_index >= 0 &&
					(reason == 1 || target_idx == g_forge.grabbed_live_index))
				{
					forge_3d_rollback_rejected_grab(g_forge.grabbed_live_index);
				}
				forge_set_status("Co-Op Edit Rejected: %s",
					(reason >= 0 && reason <= 4) ? s_reasons[reason] : "Conflict");
			}
			return 1;
		}
		else if (strncmp(text, "!FXP:", 5) == 0)
		{
			unsigned int live_idx_u = 0, gflags = 0x0FFFu, pmode = 0, gid = 0;
			int team = -1, rsec = 0;
			if (sscanf(text + 5, "%X:%d:%X:%u:%d:%u", &live_idx_u, &team, &gflags, &pmode, &rsec, &gid) == 6)
			{
				int32_t target_idx = forge_resolve_target_live_idx((int)live_idx_u, -1);
				if (target_idx >= 0)
				{
					struct forge_live_instance *inst = &g_forge.live_instances[target_idx];
					if (team < -1) team = -1;
					if (team > 15) team = 15;
					if (pmode >= NUMBER_OF_FORGE_PHYSICS_MODES) pmode = _forge_physics_normal;
					if (rsec < 0) rsec = 0;
					if (rsec > 600) rsec = 600;
					if (gid > FORGE_MAX_WELD_GROUPS) gid = 0;
					inst->team_designator = (int16_t)team;
					inst->gametype_flags = (uint16_t)gflags;
					inst->respawn_timer_sec = (int16_t)rsec;
					forge_3d_physics_mode_apply(target_idx, (uint8_t)pmode);
					forge_3d_weld_group_apply(target_idx, (uint8_t)gid);
					if (inst->object_index != NONE)
					{
						int held = (g_forge.grabbed_live_index == target_idx || inst->net_grab_owner != OF_GRAB_OWNER_NONE) ? 1 : 0;
						forge_client_configure_linked_object(target_idx, inst->object_index, held);
					}
				}
			}
			return 1;
		}
		else if (strncmp(text, "!FL:", 4) == 0)
		{
			int live_idx = -1, on = 0;
			if (sscanf(text + 4, "%d:%d", &live_idx, &on) == 2)
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, -1);
				if (target_idx >= 0)
					openforge_3d_set_locked(target_idx, on, 0);
			}
			return 1;
		}
		else if (strncmp(text, "!FEV:", 5) == 0)
		{
			int az = 0, el = 0, fog = -1, r = 128, g = 140, b = 160, sun_ov = 1;
			int n = sscanf(text + 5, "%d:%d:%d:%d:%d:%d:%d", &az, &el, &fog, &r, &g, &b, &sun_ov);
			if (n >= 6)
			{
				struct openforge_env_state *ev = openforge_env_get_mut();
				if (n >= 7)
					ev->sun_override = (sun_ov != 0) ? 1 : 0;
				else
					ev->sun_override = 1;
				ev->sun_azimuth_deg = (float)az;
				ev->sun_elevation_deg = (float)el;
				if (fog >= 0)
				{
					ev->outdoor_override = 1;
					ev->outdoor_density = (float)fog / 100.0f;
					ev->outdoor_color[0] = (float)r / 255.0f;
					ev->outdoor_color[1] = (float)g / 255.0f;
					ev->outdoor_color[2] = (float)b / 255.0f;
				}
				else
				{
					ev->outdoor_override = 0;
				}
				openforge_env_apply_live();
			}
			return 1;
		}
		else if (strncmp(text, "!FPR:", 5) == 0)
		{
			int pm = -1, perm = 0, hdel = 0;
			if (sscanf(text + 5, "%d:%d:%d", &pm, &perm, &hdel) == 3)
			{
				s_host_only_delete_bake = hdel ? 1 : 0;
				if (pm >= 0 && pm < FORGE_MAX_CLIENT_MACHINES && perm >= OF_PERM_FULL && perm <= OF_PERM_VIEW_ONLY)
					s_machine_perm[pm] = (uint8_t)perm;
			}
			return 1;
		}
		else if (strncmp(text, "!FD:", 4) == 0)
		{
			int live_idx = -1, obj_abs = -1;
			if (sscanf(text + 4, "%d:%d", &live_idx, &obj_abs) >= 1)
			{
				int32_t target_idx = forge_resolve_target_live_idx(live_idx, obj_abs);
				if (target_idx >= 0)
				{
					int k;
					for (k = 0; k < FORGE_MAX_TRACKED_NET_OBJECTS; k++)
					{
						if (g_net_obj_live_index[k] == target_idx)
						{
							g_net_obj_live_index[k] = -1;
							g_net_obj_is_held[k] = 0;
						}
					}
					if (obj_abs >= 0 && obj_abs < FORGE_MAX_TRACKED_NET_OBJECTS)
					{
						g_net_obj_live_index[obj_abs] = -1;
						g_net_obj_is_held[obj_abs] = 0;
					}
					forge_3d_delete_instance(target_idx, 0);
				}
			}
			return 1;
		}
	}

	return 1;
}

void forge_network_handle_up(long machine_index, void const *entries)
{
	struct distributed_forge_message msg;

	if (!entries)
		return;
	memcpy(&msg, entries, sizeof(msg));
	msg.text[sizeof(msg.text) - 1] = '\0';
	forge_network_intercept_chat_packet(machine_index, msg.text, 1);
}

void forge_network_handle_down(void const *entries)
{
	struct distributed_forge_message msg;

	if (!entries)
		return;
	memcpy(&msg, entries, sizeof(msg));
	msg.text[sizeof(msg.text) - 1] = '\0';
	forge_network_intercept_chat_packet(NONE, msg.text, 0);
}

void forge_network_pre_handle_object_changes(void const *entries, short count)
{
	struct forge_distributed_object_change *changes = (struct forge_distributed_object_change *)entries;
	uint32_t base_tag_count = forge_get_base_map_tag_count();
	short i;

	memset(g_suppressed_change_slots, 0, sizeof(g_suppressed_change_slots));
	if (!changes || count <= 0)
		return;

	for (i = 0; i < count; i++)
	{
		if (changes[i].change == 0 /* _object_change_create */ && changes[i].object_index != NONE)
		{
			int obj_abs = (int)DATUM_INDEX_TO_ABSOLUTE_INDEX(changes[i].object_index);
			if (obj_abs >= 0 && obj_abs < FORGE_MAX_TRACKED_NET_OBJECTS)
			{
				if (changes[i].owner_player_index != (byte)NONE)
				{
					/* A player-owned unit/biped is never a Forge-spawned prop/weapon:
					   clear any stale tracking on this reused datum slot so we never
					   overwrite the respawned player's biped definition_index. */
					g_net_obj_has_deferred_create[obj_abs] = 0;
					g_net_obj_def_index[obj_abs] = NONE;
					g_net_obj_live_index[obj_abs] = -1;
					g_net_obj_is_held[obj_abs] = 0;
					continue;
				}
				g_net_obj_deferred_create[obj_abs] = changes[i];
				g_net_obj_has_deferred_create[obj_abs] = 1;
				if (g_net_obj_def_index[obj_abs] != NONE)
				{
					changes[i].definition_index = g_net_obj_def_index[obj_abs];
				}
				else if (base_tag_count > 0 &&
						 changes[i].definition_index != NONE &&
						 (uint32_t)DATUM_INDEX_TO_ABSOLUTE_INDEX(changes[i].definition_index) >= base_tag_count)
				{
					/* Dynamic tag from Host not yet resolved on Client via !FH: — defer creation cleanly */
					if (i < (short)sizeof(g_suppressed_change_slots))
					{
						g_suppressed_change_slots[i] = 1;
						changes[i].change = 0xFF;
					}
				}
			}
		}
		else if (changes[i].change == 1 /* _object_change_delete */ && changes[i].object_index != NONE)
		{
			int obj_abs = (int)DATUM_INDEX_TO_ABSOLUTE_INDEX(changes[i].object_index);
			if (obj_abs >= 0 && obj_abs < FORGE_MAX_TRACKED_NET_OBJECTS)
			{
				g_net_obj_has_deferred_create[obj_abs] = 0;
			}
		}
	}
}

void forge_network_post_handle_object_changes(void const *entries, short count)
{
	struct forge_distributed_object_change *changes = (struct forge_distributed_object_change *)entries;
	short i;

	if (!changes || count <= 0)
		return;

	for (i = 0; i < count; i++)
	{
		if (i < (short)sizeof(g_suppressed_change_slots) && g_suppressed_change_slots[i])
		{
			changes[i].change = 0;
			continue;
		}
		if (changes[i].change == 0 /* _object_change_create */ && changes[i].object_index != NONE)
		{
			int obj_abs = (int)DATUM_INDEX_TO_ABSOLUTE_INDEX(changes[i].object_index);
			if (obj_abs >= 0 && obj_abs < FORGE_MAX_TRACKED_NET_OBJECTS)
			{
				long existing_obj = forge_find_live_object_by_abs_index(obj_abs);
				if (existing_obj != NONE)
				{
					int32_t live_idx = g_net_obj_live_index[obj_abs];
					int is_held = g_net_obj_is_held[obj_abs] ? 1 : 0;
					g_net_obj_has_deferred_create[obj_abs] = 0;
					if (live_idx >= 0 && g_forge.grabbed_live_index == live_idx)
						is_held = 1;
					forge_client_configure_linked_object(live_idx, existing_obj, is_held);
				}
			}
		}
	}
}

/* ---------- Deterministic Co-Op Sync & Conflict Arbitration Self-Test (--openforge-coop-sync-test) */

struct coop_sim_obj
{
	int active;
	uint32_t hash;
	float x, y, z, yaw;
	uint8_t locked;
	int8_t owner;
	uint32_t seq;
};

struct coop_sim_peer
{
	struct coop_sim_obj objs[32];
	uint8_t perms[4];
	int host_only_del;
	int env_az;
	int nack_count;
};

static int coop_sim_find_hash_slot(struct coop_sim_peer *p, uint32_t h)
{
	int i;
	for (i = 0; i < 32; i++)
		if (p->objs[i].active && p->objs[i].hash == h) return i;
	for (i = 0; i < 32; i++)
		if (!p->objs[i].active) return i;
	return -1;
}

static void coop_sim_host_handle(
	struct coop_sim_peer *host,
	int sender,
	char const *pkt,
	char out_bcast[][96],
	int *out_bcast_cnt,
	char out_nack[96])
{
	int perm = (sender >= 0 && sender < 4) ? host->perms[sender] : OF_PERM_FULL;
	out_nack[0] = '\0';
	*out_bcast_cnt = 0;

	if (perm == OF_PERM_VIEW_ONLY)
	{
		snprintf(out_nack, 96, "!FNACK:-1:1");
		return;
	}
	if (strncmp(pkt, "!FS:", 4) == 0)
	{
		unsigned int h = 0;
		float x = 0, y = 0, z = 0;
		int ycr = 0;
		if (sscanf(pkt + 4, "%X:%f:%f:%f:%d", &h, &x, &y, &z, &ycr) == 5)
		{
			int slot = coop_sim_find_hash_slot(host, h);
			if (slot >= 0)
			{
				host->objs[slot].active = 1;
				host->objs[slot].hash = h;
				host->objs[slot].x = x; host->objs[slot].y = y; host->objs[slot].z = z;
				host->objs[slot].yaw = (float)ycr / 100.0f;
				host->objs[slot].locked = 0;
				host->objs[slot].owner = -1;
				host->objs[slot].seq++;
				snprintf(out_bcast[(*out_bcast_cnt)++], 96, "!FH:%d:%X:%.2f:%.2f:%.2f:%d",
					slot, h, x, y, z, ycr);
			}
		}
	}
	else if (strncmp(pkt, "!FG:", 4) == 0)
	{
		int slot = -1, acq = 0;
		if (sscanf(pkt + 4, "%d:%d", &slot, &acq) == 2 && slot >= 0 && slot < 32 && host->objs[slot].active)
		{
			if (host->objs[slot].locked)
				snprintf(out_nack, 96, "!FNACK:%d:2", slot);
			else if (acq && host->objs[slot].owner >= 0 && host->objs[slot].owner != (int8_t)sender)
				snprintf(out_nack, 96, "!FNACK:%d:3", slot);
			else
			{
				host->objs[slot].owner = acq ? (int8_t)sender : (host->objs[slot].owner == (int8_t)sender ? -1 : host->objs[slot].owner);
				host->objs[slot].seq++;
				snprintf(out_bcast[(*out_bcast_cnt)++], 96, "!FG:%d:%d", slot, (int)host->objs[slot].owner);
			}
		}
	}
	else if (strncmp(pkt, "!FM:", 4) == 0)
	{
		int slot = -1, ycr = 0, held = 0;
		float x = 0, y = 0, z = 0;
		if (sscanf(pkt + 4, "%d:%f:%f:%f:%d:%d", &slot, &x, &y, &z, &ycr, &held) == 6 &&
			slot >= 0 && slot < 32 && host->objs[slot].active)
		{
			if (host->objs[slot].locked)
			{
				snprintf(out_nack, 96, "!FNACK:%d:2", slot);
			}
			else if (host->objs[slot].owner >= 0 && host->objs[slot].owner != (int8_t)sender)
			{
				snprintf(out_nack, 96, "!FNACK:%d:3", slot);
			}
			else
			{
				host->objs[slot].x = x; host->objs[slot].y = y; host->objs[slot].z = z;
				host->objs[slot].yaw = (float)ycr / 100.0f;
				host->objs[slot].owner = held ? (int8_t)sender : -1;
				host->objs[slot].seq++;
				snprintf(out_bcast[(*out_bcast_cnt)++], 96, "!FM:%d:%.2f:%.2f:%.2f:%d:%d",
					slot, x, y, z, ycr, held);
			}
		}
	}
	else if (strncmp(pkt, "!FL:", 4) == 0)
	{
		int slot = -1, on = 0;
		if (sscanf(pkt + 4, "%d:%d", &slot, &on) == 2 && slot >= 0 && slot < 32 && host->objs[slot].active)
		{
			if (host->host_only_del || perm != OF_PERM_FULL)
			{
				snprintf(out_nack, 96, "!FNACK:%d:%d", slot, host->host_only_del ? 4 : 1);
				return;
			}
			host->objs[slot].locked = on ? 1u : 0u;
			if (on) host->objs[slot].owner = -1;
			host->objs[slot].seq++;
			snprintf(out_bcast[(*out_bcast_cnt)++], 96, "!FL:%d:%d", slot, on ? 1 : 0);
		}
	}
	else if (strncmp(pkt, "!FD:", 4) == 0)
	{
		int slot = -1;
		if (sscanf(pkt + 4, "%d", &slot) == 1 && slot >= 0 && slot < 32 && host->objs[slot].active)
		{
			if (host->host_only_del || perm != OF_PERM_FULL)
				snprintf(out_nack, 96, "!FNACK:%d:%d", slot, host->host_only_del ? 4 : 1);
			else if (host->objs[slot].locked)
				snprintf(out_nack, 96, "!FNACK:%d:2", slot);
			else if (host->objs[slot].owner >= 0 && host->objs[slot].owner != (int8_t)sender)
				snprintf(out_nack, 96, "!FNACK:%d:3", slot);
			else
			{
				memset(&host->objs[slot], 0, sizeof(host->objs[slot]));
				host->objs[slot].owner = -1;
				snprintf(out_bcast[(*out_bcast_cnt)++], 96, "!FD:%d", slot);
			}
		}
	}
	else if (strncmp(pkt, "!FEV:", 5) == 0)
	{
		int az = 0;
		if (sscanf(pkt + 5, "%d", &az) == 1)
		{
			host->env_az = az;
			snprintf(out_bcast[(*out_bcast_cnt)++], 96, "!FEV:%d", az);
		}
	}
}

static void coop_sim_client_apply(struct coop_sim_peer *cli, char const *pkt)
{
	if (strncmp(pkt, "!FNACK:", 7) == 0)
	{
		cli->nack_count++;
		return;
	}
	if (strncmp(pkt, "!FH:", 4) == 0)
	{
		int slot = -1, ycr = 0;
		unsigned int h = 0;
		float x = 0, y = 0, z = 0;
		if (sscanf(pkt + 4, "%d:%X:%f:%f:%f:%d", &slot, &h, &x, &y, &z, &ycr) == 6 && slot >= 0 && slot < 32)
		{
			cli->objs[slot].active = 1;
			cli->objs[slot].hash = h;
			cli->objs[slot].x = x; cli->objs[slot].y = y; cli->objs[slot].z = z;
			cli->objs[slot].yaw = (float)ycr / 100.0f;
		}
	}
	else if (strncmp(pkt, "!FM:", 4) == 0)
	{
		int slot = -1, ycr = 0, held = 0;
		float x = 0, y = 0, z = 0;
		if (sscanf(pkt + 4, "%d:%f:%f:%f:%d:%d", &slot, &x, &y, &z, &ycr, &held) == 6 && slot >= 0 && slot < 32)
		{
			cli->objs[slot].active = 1;
			cli->objs[slot].x = x; cli->objs[slot].y = y; cli->objs[slot].z = z;
			cli->objs[slot].yaw = (float)ycr / 100.0f;
		}
	}
	else if (strncmp(pkt, "!FL:", 4) == 0)
	{
		int slot = -1, on = 0;
		if (sscanf(pkt + 4, "%d:%d", &slot, &on) == 2 && slot >= 0 && slot < 32)
		{
			cli->objs[slot].locked = on ? 1u : 0u;
			if (on) cli->objs[slot].owner = -1;
		}
	}
	else if (strncmp(pkt, "!FG:", 4) == 0)
	{
		int slot = -1, ow = -1;
		if (sscanf(pkt + 4, "%d:%d", &slot, &ow) == 2 && slot >= 0 && slot < 32)
			cli->objs[slot].owner = (int8_t)ow;
	}
	else if (strncmp(pkt, "!FD:", 4) == 0)
	{
		int slot = -1;
		if (sscanf(pkt + 4, "%d", &slot) == 1 && slot >= 0 && slot < 32)
		{
			memset(&cli->objs[slot], 0, sizeof(cli->objs[slot]));
			cli->objs[slot].owner = -1;
		}
	}
	else if (strncmp(pkt, "!FEV:", 5) == 0)
	{
		int az = 0;
		if (sscanf(pkt + 5, "%d", &az) == 1)
			cli->env_az = az;
	}
	else if (strncmp(pkt, "!FPR:", 5) == 0)
	{
		int pm = 0, perm = 0, hdel = 0;
		if (sscanf(pkt + 5, "%d:%d:%d", &pm, &perm, &hdel) == 3)
		{
			cli->host_only_del = hdel ? 1 : 0;
			if (pm >= 0 && pm < 4) cli->perms[pm] = (uint8_t)perm;
		}
	}
}

static void coop_sim_full_sync(struct coop_sim_peer const *host, struct coop_sim_peer *cli)
{
	int i;
	memset(cli->objs, 0, sizeof(cli->objs));
	for (i = 0; i < 32; i++)
		cli->objs[i].owner = -1;
	for (i = 0; i < 32; i++)
	{
		if (host->objs[i].active)
		{
			char m[96];
			snprintf(m, sizeof(m), "!FH:%d:%X:%.2f:%.2f:%.2f:%d",
				i, host->objs[i].hash, host->objs[i].x, host->objs[i].y, host->objs[i].z,
				(int)(host->objs[i].yaw * 100.0f));
			coop_sim_client_apply(cli, m);
			if (host->objs[i].locked)
			{
				snprintf(m, sizeof(m), "!FL:%d:1", i);
				coop_sim_client_apply(cli, m);
			}
			if (host->objs[i].owner >= 0)
			{
				snprintf(m, sizeof(m), "!FG:%d:%d", i, (int)host->objs[i].owner);
				coop_sim_client_apply(cli, m);
			}
		}
	}
	{
		char m[96];
		snprintf(m, sizeof(m), "!FEV:%d", host->env_az);
		coop_sim_client_apply(cli, m);
		for (i = 0; i < 4; i++)
		{
			snprintf(m, sizeof(m), "!FPR:%d:%d:%d", i, host->perms[i], host->host_only_del);
			coop_sim_client_apply(cli, m);
		}
	}
}

int openforge_network_run_coop_sync_self_test(char *err, size_t err_cap)
{
	struct coop_sim_peer host, cli[3];
	uint32_t rng = 0x5EED1900u;
	int step, ci, bcnt, viewer_nacks = 0, lock_nacks = 0, lease_nacks = 0, hdel_nacks = 0, drops = 0;
	char bcast[4][96], nack[96];

	if (err && err_cap > 0) err[0] = '\0';
	memset(&host, 0, sizeof(host));
	memset(cli, 0, sizeof(cli));
	for (step = 0; step < 32; step++)
	{
		host.objs[step].owner = -1;
		for (ci = 0; ci < 3; ci++)
			cli[ci].objs[step].owner = -1;
	}
	host.perms[0] = OF_PERM_FULL;
	host.perms[1] = OF_PERM_FULL;
	host.perms[2] = OF_PERM_VIEW_ONLY;
	host.perms[3] = OF_PERM_FULL;
	for (ci = 0; ci < 3; ci++) memcpy(cli[ci].perms, host.perms, sizeof(host.perms));

	for (step = 0; step < 8; step++)
	{
		char pkt[96];
		snprintf(pkt, sizeof(pkt), "!FS:%X:%.2f:%.2f:1.00:45", 0xA000u + (unsigned)step, (float)step * 2.0f, 3.0f);
		coop_sim_host_handle(&host, 1, pkt, bcast, &bcnt, nack);
		for (ci = 0; ci < 2; ci++)
			if (bcnt > 0) coop_sim_client_apply(&cli[ci], bcast[0]);
	}

	coop_sim_host_handle(&host, 1, "!FG:0:1", bcast, &bcnt, nack);
	if (bcnt > 0) for (ci = 0; ci < 2; ci++) coop_sim_client_apply(&cli[ci], bcast[0]);
	coop_sim_host_handle(&host, 3, "!FM:0:9.00:9.00:1.00:0:1", bcast, &bcnt, nack);
	if (strncmp(nack, "!FNACK:0:3", 10) != 0)
	{
		if (err) snprintf(err, err_cap, "concurrent grab lease conflict did not emit FNACK:3 (%s)", nack);
		return 0;
	}
	lease_nacks++;
	coop_sim_host_handle(&host, 1, "!FG:0:0", bcast, &bcnt, nack);
	if (bcnt > 0) for (ci = 0; ci < 2; ci++) coop_sim_client_apply(&cli[ci], bcast[0]);
	coop_sim_host_handle(&host, 3, "!FG:0:1", bcast, &bcnt, nack);
	if (nack[0] || host.objs[0].owner != 3)
	{
		if (err) snprintf(err, err_cap, "released grab lease failed to reassign to peer 3");
		return 0;
	}
	coop_sim_host_handle(&host, 3, "!FG:0:0", bcast, &bcnt, nack);

	coop_sim_host_handle(&host, 1, "!FL:1:1", bcast, &bcnt, nack);
	if (bcnt > 0) for (ci = 0; ci < 2; ci++) coop_sim_client_apply(&cli[ci], bcast[0]);
	coop_sim_host_handle(&host, 1, "!FM:1:4.00:4.00:2.00:0:0", bcast, &bcnt, nack);
	if (strncmp(nack, "!FNACK:1:2", 10) != 0)
	{
		if (err) snprintf(err, err_cap, "locked object edit did not emit FNACK:2 (%s)", nack);
		return 0;
	}
	lock_nacks++;

	coop_sim_host_handle(&host, 2, "!FS:DEAD01:1.00:1.00:1.00:0", bcast, &bcnt, nack);
	if (strncmp(nack, "!FNACK:-1:1", 11) == 0) viewer_nacks++;
	coop_sim_host_handle(&host, 2, "!FD:0", bcast, &bcnt, nack);
	if (strncmp(nack, "!FNACK:-1:1", 11) == 0) viewer_nacks++;

	host.host_only_del = 1;
	coop_sim_host_handle(&host, 1, "!FD:2", bcast, &bcnt, nack);
	if (strncmp(nack, "!FNACK:2:4", 10) == 0 && host.objs[2].active) hdel_nacks++;
	host.host_only_del = 0;

	for (step = 0; step < 240; step++)
	{
		char pkt[96];
		int sender, kind, slot;
		rng = rng * 1664525u + 1013904223u;
		sender = (int)((rng >> 28) % 3u) + 1;
		kind = (int)((rng >> 20) % 5u);
		slot = (int)((rng >> 16) % 8u);
		if (kind == 0)
			snprintf(pkt, sizeof(pkt), "!FM:%d:%.2f:%.2f:1.50:%d:0", slot, (float)(step % 25), (float)((step * 3) % 19), (step * 15) % 360);
		else if (kind == 1)
			snprintf(pkt, sizeof(pkt), "!FL:%d:%d", slot, (step & 1));
		else if (kind == 2)
			snprintf(pkt, sizeof(pkt), "!FEV:%d", (step * 11) % 360);
		else if (kind == 3)
			snprintf(pkt, sizeof(pkt), "!FG:%d:%d", slot, (step & 1));
		else
			snprintf(pkt, sizeof(pkt), "!FS:%X:%.2f:%.2f:1.00:90", 0xB000u + (unsigned)(step % 12), (float)slot, 2.0f);

		coop_sim_host_handle(&host, sender, pkt, bcast, &bcnt, nack);
		if (nack[0])
		{
			coop_sim_client_apply(&cli[sender - 1], nack);
			if (sender == 2) viewer_nacks++;
		}
		for (ci = 0; ci < 2; ci++)
		{
			rng = rng * 1664525u + 1013904223u;
			if ((rng % 100u) < 15u)
			{
				drops++;
				continue;
			}
			if (bcnt > 0) coop_sim_client_apply(&cli[ci], bcast[0]);
		}
	}

	for (ci = 0; ci < 3; ci++)
		coop_sim_full_sync(&host, &cli[ci]);

	for (ci = 0; ci < 3; ci++)
	{
		int s;
		if (cli[ci].env_az != host.env_az || cli[ci].host_only_del != host.host_only_del)
		{
			if (err) snprintf(err, err_cap, "peer %d env/perm divergence after !FQ", ci);
			return 0;
		}
		for (s = 0; s < 32; s++)
		{
			if (cli[ci].objs[s].active != host.objs[s].active)
			{
				if (err) snprintf(err, err_cap, "peer %d slot %d active mismatch", ci, s);
				return 0;
			}
			if (host.objs[s].active &&
				(cli[ci].objs[s].hash != host.objs[s].hash ||
				 cli[ci].objs[s].locked != host.objs[s].locked ||
				 cli[ci].objs[s].owner != host.objs[s].owner ||
				 (cli[ci].objs[s].x - host.objs[s].x) > 0.02f ||
				 (cli[ci].objs[s].x - host.objs[s].x) < -0.02f))
			{
				if (err) snprintf(err, err_cap, "peer %d slot %d transform/lock mismatch", ci, s);
				return 0;
			}
		}
	}

	if (viewer_nacks < 2 || lock_nacks < 1 || lease_nacks < 1 || hdel_nacks < 1)
	{
		if (err) snprintf(err, err_cap, "insufficient nacks (v=%d l=%d g=%d h=%d)", viewer_nacks, lock_nacks, lease_nacks, hdel_nacks);
		return 0;
	}

	printf("OPENFORGE COOP SYNC TEST PASS: 240+ ops drops=%d nacks(view=%d lock=%d lease=%d hdel=%d) 3/3 peers converged via !FQ\n",
		drops, viewer_nacks, lock_nacks, lease_nacks, hdel_nacks);
	return 1;
}
