#ifndef OPENFORGE_FABERLIVE_H
#define OPENFORGE_FABERLIVE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void openforge_faberlive_init(void);
void openforge_faberlive_poll(void);
void openforge_faberlive_shutdown(void);
int openforge_faberlive_open_guide(int initial_tab);
int openforge_faberlive_open_auth(void);
int openforge_faberlive_get_gamertag(char *out_buf, size_t cap);
int openforge_faberlive_generate_device_code(char *out_code, size_t cap);
void openforge_faberlive_record_event(char const *event_type, char const *detail, int objects_count);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_FABERLIVE_H */
