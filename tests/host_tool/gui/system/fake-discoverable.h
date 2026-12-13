/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_TEST_FAKE_DISCOVERABLE_H
#define FPLINUX_TEST_FAKE_DISCOVERABLE_H

#include <stdbool.h>
#include <stdint.h>

struct fake_discoverable;

struct fake_discoverable *fake_discoverable_start(void);
void fake_discoverable_stop(struct fake_discoverable *fake);
void fake_discoverable_pump(struct fake_discoverable *fake);

/* A standard Adapter1.Discoverable change by another client. */
void fake_discoverable_set_external(struct fake_discoverable *fake,
				    bool discoverable);
/* The configured choice that a LIAC window must not overwrite. */
void fake_discoverable_set_configured_mode(struct fake_discoverable *fake,
					   uint8_t mode);
void fake_discoverable_set_timeout(struct fake_discoverable *fake,
				   uint32_t timeout);
void fake_discoverable_set_pairable_timeout(struct fake_discoverable *fake,
					    uint32_t timeout);
void fake_discoverable_set_connectable(struct fake_discoverable *fake,
				       bool connectable);
/* InterfacesRemoved/Added, including the adapter-removal case. */
void fake_discoverable_remove_adapter(struct fake_discoverable *fake,
				      bool private_only);
void fake_discoverable_add_adapter(struct fake_discoverable *fake);
/* The private policy's limited-timeout restore. */
void fake_discoverable_expire(struct fake_discoverable *fake, uint8_t mode);
void fake_discoverable_set_powered(struct fake_discoverable *fake,
				   bool powered);
void fake_discoverable_set_pairable(struct fake_discoverable *fake,
				    bool pairable);
/* answer=false replies b false; silent=true holds the method call. */
void fake_discoverable_set_answer(struct fake_discoverable *fake, bool answer,
				  bool silent);
/* Reply with a named D-Bus error instead of a boolean. */
void fake_discoverable_set_answer_error(struct fake_discoverable *fake,
					const char *name);
/* Hold the next StartDiscovery/StopDiscovery reply. */
void fake_discoverable_set_silent_discovery(struct fake_discoverable *fake,
					    bool silent);
bool fake_discoverable_has_held_discovery(const struct fake_discoverable *fake);
void fake_discoverable_release_discovery(struct fake_discoverable *fake);
void fake_discoverable_release_silent(struct fake_discoverable *fake,
				      bool answer);

bool fake_discoverable_pairable(const struct fake_discoverable *fake);
bool fake_discoverable_discoverable(const struct fake_discoverable *fake);
bool fake_discoverable_connectable(const struct fake_discoverable *fake);
uint32_t fake_discoverable_timeout(const struct fake_discoverable *fake);
uint32_t
fake_discoverable_pairable_timeout(const struct fake_discoverable *fake);
unsigned int
fake_discoverable_set_mode_calls(const struct fake_discoverable *fake);
unsigned int
fake_discoverable_property_sets(const struct fake_discoverable *fake);
unsigned int
fake_discoverable_pairable_sets(const struct fake_discoverable *fake);
unsigned int
fake_discoverable_pairable_timeout_sets(const struct fake_discoverable *fake);
unsigned int
fake_discoverable_connectable_sets(const struct fake_discoverable *fake);
unsigned int
fake_discoverable_object_manager_calls(const struct fake_discoverable *fake);
unsigned int fake_discoverable_mode_gets(const struct fake_discoverable *fake);
unsigned int
fake_discoverable_discoverable_gets(const struct fake_discoverable *fake);
uint8_t fake_discoverable_last_mode(const struct fake_discoverable *fake);
uint16_t fake_discoverable_last_timeout(const struct fake_discoverable *fake);

#endif
