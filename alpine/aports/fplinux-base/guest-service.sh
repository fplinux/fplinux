# SPDX-License-Identifier: GPL-2.0-only

# Each service declares a fixed, space-separated list of required features.
# shellcheck disable=SC2086
if ! /usr/libexec/fplinux/guest-feature $guest_features; then
	start() {
		einfo "$RC_SVCNAME unavailable"
	}

	stop() {
		return 0
	}

	status() {
		einfo "$RC_SVCNAME unavailable"
	}
fi
