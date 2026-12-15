// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_button: holding the button for 10 seconds clears the admin password
// and nothing else (docs/settings-page.md#admin-password).

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// `cleared` runs after the password is gone, so open sessions can end.
void kb_button_start(void (*cleared)(void));

#ifdef __cplusplus
}
#endif
