#ifndef OPENFORGE_MIGRATOR_H
#define OPENFORGE_MIGRATOR_H

#ifdef __cplusplus
extern "C" {
#endif

#define OPENFORGE_LAYOUT_VERSION 2

/* Non-destructively consolidates legacy standalone OpenForge directory layouts
 * (OpenForge_data/ and stray root packs/) into OpenForge/ at startup.
 * Skipped automatically whenever HALO_DATA_ROOT is set (FaberOnline mount). */
void openforge_migrator_run(void);
int openforge_migrator_run_at(char const *root_dir);
int openforge_migrator_run_self_test(void);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_MIGRATOR_H */
