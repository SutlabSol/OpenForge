/*
FORGE_NETWORK.C (test)

Tests distributed Forge wire definitions (170/171), packet formatting (!FXP:),
Phased client flags, edit permission gating, and per-machine rate limits.
*/

#include "harness.h"

#include <math.h>
#include <stdint.h>

#define FORGE_TAG_PATH_MAX 256

#include "defs.inc"
#include "under_test.inc"

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	CASE("wire")
	{
		CHECK(_distributed_message_forge_up == 170, "client->host message ID must be 170");
		CHECK(_distributed_message_forge_down == 171, "host->client message ID must be 171");
		CHECK((_distributed_message_forge_up > 114 && _distributed_message_forge_up < 160) || _distributed_message_forge_up > 163,
			"forge_up must not collide with OpenCE/FaberCore IDs");
		CHECK((_distributed_message_forge_down > 114 && _distributed_message_forge_down < 160) || _distributed_message_forge_down > 163,
			"forge_down must not collide with OpenCE/FaberCore IDs");
		CHECK(DISTRIBUTED_FORGE_PAYLOAD_SIZE == 64, "payload size must be 64");
		CHECK(sizeof(struct distributed_forge_message) == 68, "wire struct must be 68 bytes");
	}
	else CASE("coords")
	{
		CHECK(forge_net_coords_valid(10.0f, -25.5f, 3.0f, 157, -50, 0), "normal coordinates accepted");
		CHECK(!forge_net_coords_valid(NAN, 0.0f, 0.0f, 0, 0, 0), "NaN coordinate rejected");
		CHECK(!forge_net_coords_valid(60000.0f, 0.0f, 0.0f, 0, 0, 0), "out-of-range coordinate rejected");
		CHECK(!forge_net_coords_valid(0.0f, 0.0f, 0.0f, 200000, 0, 0), "out-of-range yaw rejected");
	}
	else CASE("props")
	{
		struct forge_live_instance inst;
		char buf[64];
		memset(&inst, 0, sizeof(inst));
		inst.team_designator = 1;
		inst.gametype_flags = 0x0002u;
		inst.physics_mode = 1;
		inst.respawn_timer_sec = 45;
		inst.group_id = 3;
		forge_format_props_packet(buf, sizeof(buf), 12, &inst);
		CHECK(strcmp(buf, "!FXP:C:1:2:1:45:3") == 0,
			"expected compact 6-field !FXP packet");
	}
	else CASE("hash")
	{
		uint32_t a = forge_catalog_entry_hash('weap', "weapons/assault rifle/Assault Rifle");
		uint32_t b = forge_catalog_entry_hash('weap', "WEAPONS\\assault rifle\\assault rifle");
		CHECK(a != 0u && a == b, "network catalog hash must normalize slashes and ASCII case");
	}
	else CASE("phased_sync")
	{
		unsigned long flags = 0UL;
		forge_net_apply_linked_physics_flags(&flags, _forge_physics_phased, 0, 0);
		CHECK((flags & (1UL << _object_no_collisions_bit)) != 0UL,
			"Phased client link must set no_collisions");
		CHECK((flags & (1UL << _object_forge_phased_bit)) != 0UL,
			"Phased client link must set forge_phased_bit");
		forge_net_apply_linked_physics_flags(&flags, _forge_physics_fixed, 0, 0);
		CHECK((flags & (1UL << _object_no_collisions_bit)) == 0UL &&
			(flags & (1UL << _object_forge_phased_bit)) == 0UL,
			"Switching away from Phased clears both bits");
	}
	else CASE("edit_permissions")
	{
		CHECK(forge_net_client_edit_allowed(OF_PERM_FULL, 0, "!FS:1234:0:0:0:0:0:0:0") == 1, "full allows !FS:");
		CHECK(forge_net_client_edit_allowed(OF_PERM_FULL, 0, "!FD:0:-1") == 1, "full allows !FD:");
		CHECK(forge_net_client_edit_allowed(OF_PERM_FULL, 1, "!FD:0:-1") == 0, "host-only delete blocks !FD:");
		CHECK(forge_net_client_edit_allowed(OF_PERM_BUILD_MOVE, 0, "!FS:1:0:0:0:0:0:0:0") == 1, "build/move allows !FS:");
		CHECK(forge_net_client_edit_allowed(OF_PERM_BUILD_MOVE, 0, "!FD:0:-1") == 0, "build/move blocks !FD:");
		CHECK(forge_net_client_edit_allowed(OF_PERM_BUILD_MOVE, 0, "!FL:0:1") == 0, "build/move blocks !FL:");

		CHECK(forge_net_client_edit_allowed(OF_PERM_VIEW_ONLY, 0, "!FT:0:1:0:0:0:0:0") == 1, "view-only allows !FT:");
		CHECK(forge_net_client_edit_allowed(OF_PERM_VIEW_ONLY, 0, "!FQ") == 1, "view-only allows !FQ");
		CHECK(forge_net_client_edit_allowed(OF_PERM_VIEW_ONLY, 0, "!FS:1:0:0:0:0:0:0:0") == 0, "view-only blocks !FS:");
		CHECK(forge_net_client_edit_allowed(OF_PERM_VIEW_ONLY, 0, "!FM:0:-1:0:0:0:0:0:0") == 0, "view-only blocks !FM:");
		CHECK(forge_net_client_edit_allowed(OF_PERM_VIEW_ONLY, 0, "!FXP:0:0:0:0:0:0") == 0, "view-only blocks !FXP:");
	}
	else CASE("rate_limits")
	{
		struct forge_machine_rate_bucket b;
		int i;
		memset(&b, 0, sizeof(b));

		CHECK(forge_net_packet_rate_kind("!FT:0:1:0:0:0:0:0") == -1, "!FT: exempt from rate limit");
		CHECK(forge_net_packet_rate_kind("!FM:0:0:0:0:0:0:0:0") == FORGE_RATE_TRANSFORM, "!FM: class");
		CHECK(forge_net_packet_rate_kind("!FS:1:0:0:0:0:0:0:0") == FORGE_RATE_MUTATION, "!FS: class");
		CHECK(forge_net_packet_rate_kind("!FXP:0:0:FFF:0:0:0") == FORGE_RATE_MUTATION, "!FXP: class");
		CHECK(forge_net_packet_rate_kind("!FQ") == FORGE_RATE_SYNC_REQ, "!FQ class");

		for (i = 0; i < 45; i++)
			CHECK(forge_net_rate_limit_allow(&b, 1000u, FORGE_RATE_TRANSFORM) == 1, "transform burst 45 allowed");
		CHECK(forge_net_rate_limit_allow(&b, 1000u, FORGE_RATE_TRANSFORM) == 0, "46th transform rejected");
		CHECK(forge_net_rate_limit_allow(&b, 1100u, FORGE_RATE_TRANSFORM) == 1, "transform refills after 100ms");

		for (i = 0; i < 20; i++)
			CHECK(forge_net_rate_limit_allow(&b, 1000u, FORGE_RATE_MUTATION) == 1, "mutation burst 20 allowed");
		CHECK(forge_net_rate_limit_allow(&b, 1000u, FORGE_RATE_MUTATION) == 0, "21st mutation rejected");
		CHECK(forge_net_rate_limit_allow(&b, 1200u, FORGE_RATE_MUTATION) == 1, "mutation refills after 200ms");

		CHECK(forge_net_rate_limit_allow(&b, 2000u, FORGE_RATE_SYNC_REQ) == 1, "first !FQ allowed");
		CHECK(forge_net_rate_limit_allow(&b, 3500u, FORGE_RATE_SYNC_REQ) == 0, "!FQ cooldown blocks at 1.5s");
		CHECK(forge_net_rate_limit_allow(&b, 4100u, FORGE_RATE_SYNC_REQ) == 1, "!FQ allowed after 2.1s");
	}
	return 0;
}
