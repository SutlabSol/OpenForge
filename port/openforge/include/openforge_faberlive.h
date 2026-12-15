#ifndef OPENFORGE_FABERLIVE_H
#define OPENFORGE_FABERLIVE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPENFORGE_EMBLEM_FG_COUNT 196
#define OPENFORGE_VISOR_STYLE_COUNT 16
#define OPENFORGE_ARMOR_FX_COUNT 16
#define OPENFORGE_WEAPON_SKIN_COUNT 16
#define OPENFORGE_ARMOR_SKIN_COUNT 16

struct openforge_faberlive_profile {
	int signed_in;
	int hub_managed;
	int ready;
	int nameplate;
	int nameplate_corner; /* 0=top_right, 1=top_left, 2=bottom_left, 3=bottom_right */
	int fg;
	int bg;
	int secondary_layer;
	int primary_color;
	int secondary_color;
	int background_color;
	int visor_style;
	int armor_fx;
	int visor_enabled;
	int armor_fx_enabled;
	int weapon_skin;
	int armor_skin;
	int weapon_skins_enabled;
	int armor_skins_enabled;
	int has_armor;
	char armor_line[96];
	char gamertag[32];
	char clan_tag[16];
	char country[16];
};

void openforge_faberlive_init(void);
void openforge_faberlive_poll(void);
void openforge_faberlive_shutdown(void);
int openforge_faberlive_open_guide(int initial_tab);
int openforge_faberlive_open_auth(void);
int openforge_faberlive_get_gamertag(char *out_buf, size_t cap);
int openforge_faberlive_generate_device_code(char *out_code, size_t cap);
void openforge_faberlive_record_event(char const *event_type, char const *detail, int objects_count);

int openforge_faberlive_is_ready(void);
int openforge_faberlive_is_hub_managed(void);
unsigned long openforge_faberlive_cosmetics_generation(void);
int openforge_faberlive_get_profile(struct openforge_faberlive_profile *out);
int openforge_faberlive_get_cached_cosmetic_paths(int nameplate,
	char *out_np, size_t np_cap,
	char *out_fg, size_t fg_cap,
	char *out_bg, size_t bg_cap);
void openforge_faberlive_request_cosmetics_sync(int nameplate);

int openforge_faberlive_get_armor_line(char *out_buf, size_t cap);
int openforge_faberlive_set_local_armor(char const *armor_line);
int openforge_faberlive_request_lobby_armor(char const *csv_names);
int openforge_faberlive_drain_lobby_armor(char *out_buf, size_t cap);

int openforge_faberlive_get_identity(char *out_id, size_t id_sz, char *out_key, size_t key_sz);
int openforge_faberlive_build_signed_headers(char const *method, char const *path, char const *body,
	char *out_headers, size_t headers_sz);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_FABERLIVE_H */
