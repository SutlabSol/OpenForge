/*
OPENFORGE_TEST_MODE.H

One-click Vanilla Test Map launcher & [F6] toggle:
Quick-bakes current map as clean self-contained CE v609, switches OpenForge
networking dynamically to vanilla HALO_PORT_NETWORK_VERSION, and lets creators
play solo, invite vanilla halo.exe Co-Op/MP friends, or return cleanly with [F6].
*/

#ifndef OPENFORGE_TEST_MODE_H
#define OPENFORGE_TEST_MODE_H

#ifdef __cplusplus
extern "C" {
#endif

/* Enters Vanilla Test Mode from an active Forge editor session. */
int openforge_test_mode_enter_from_editor(void);
int openforge_test_mode_enter_from_channel(int channel_id);

/* Returns to the Forge editor session from Vanilla Test Mode. */
int openforge_test_mode_return_to_editor(void);

/* Toggles between Editor and Vanilla Test Mode ([F6] or Pause Menu button). */
int openforge_test_mode_toggle(void);

/* Called from forge frame tick so [F6] works both in editor and in test mode. */
void openforge_test_mode_tick(void);

/* Clears editor test-mode tracking when returning to Main Menu. */
void openforge_test_mode_reset_on_main_menu(void);

/* Returns non-zero if a test session launched from the editor is active. */
int openforge_test_mode_from_editor_active(void);

/* Returns non-zero if editor state is queued to restore on next frame. */
int openforge_test_mode_has_pending_restore(void);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_TEST_MODE_H */
