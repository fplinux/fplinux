// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth.sdp.remote;

import org.fplinux.phoneme.bluetooth.sdp.SpecificRecordBackend;

/**
 * A specific-record backend that owns the record's language context.
 *
 * <p>The backend is the single owner. A response with its own 0x0006 list
 * becomes pending during fetch; commitContext applies it only after the
 * ServiceRecord merge succeeded. A later response without 0x0006 uses the
 * committed context.</p>
 */
public interface ContextualBackend extends SpecificRecordBackend {
    /** Sets the current context; the backend must copy it. */
    void setContext(SdpValueMapper.LanguageContext context);

    /** Applies a pending response context and returns the current copy. */
    SdpValueMapper.LanguageContext commitContext();

    /** Returns a copy of the context used for the next fetch. */
    SdpValueMapper.LanguageContext currentContext();
}
