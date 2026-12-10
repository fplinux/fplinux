/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * fplinux-phoneme LCDUI look and feel: CustomItem (P2). The runtime owns
 * the row, label, placement, clipping, focus and item commands. The
 * application paints the content when the runtime asks for pixels, and
 * this class copies the result into the native row. Optional key, pointer
 * and internal-traversal events are not delivered: getInteractionModes()
 * reports none, so item commands are the item's interaction.
 *
 * Application size callbacks run only from uCallSizeRefresh(), which is
 * called outside Display.LCDUILock (public size getters, Form show and the
 * Display invalidate event). lAppendPeer, lApplyPeerLayout and every lGet*
 * read the cached sizes and never call the application.
 */
package javax.microedition.lcdui;

class CustomItemLFImpl extends ItemLFImpl implements CustomItemLF {

    private static int nextTag = 1;

    CustomItem customItem;

    /* The current native row generation; 0 while it has no row. */
    private int tag;

    /* The application's content buffer, reused until its size changes. */
    private Image image;
    private Graphics contentGraphics;
    private int contentWidth = -1;
    private int contentHeight = -1;

    /* Cached application content sizes, in content pixels. */
    private int contentMinWidth;
    private int contentMinHeight;
    private int contentPrefWidth;
    private int contentPrefHeight;

    /* Cached public item sizes, including label, border and margins. */
    private int minimumWidth;
    private int minimumHeight;
    private int preferredWidth;
    private int preferredHeight;
    private boolean sizesValid;
    private boolean contentSizesValid;
    private boolean refreshing;
    private int sizeGeneration;

    /* Native profile insets for the current form, 0 without a peer. */
    private int margin;
    private int border;
    private int gap;

    private boolean shown;
    private boolean hidePending;
    private boolean showAfterHide;
    /* A Form being left already cleared item.owner; keep its display. */
    private Display hideDisplay;

    CustomItemLFImpl(CustomItem ci) {
        super(ci);
        customItem = ci;
    }

    /* ---- peer lifecycle ------------------------------------------------ */

    private static synchronized int newTag() {
        int result = nextTag++;
        if (nextTag <= 0) {
            nextTag = 1;
        }
        return result;
    }

    int tag() {
        return tag;
    }

    /** Invalidates the cached sizes; callers refresh outside LCDUILock. */
    void invalidateSizes() {
        sizesValid = false;
        contentSizesValid = false;
        sizeGeneration++;
    }

    /** The label or platform metrics changed; content sizes stay valid. */
    void invalidateTotals() {
        sizesValid = false;
    }

    /**
     * Queries the application's content sizes and caches both the content
     * sizes and the public item sizes. Runs outside LCDUILock.
     *
     * The first measurement uses the lock in effect, then re-applies the
     * user's original request to the real minimum through Item's policy
     * owner. If that clamp changes the lock (native insets or a wrapped
     * label made the minimum larger), another measurement runs at the
     * effective lock. The final width is then clamped again so a label that
     * wraps to fewer lines at that width does not keep a too-large height;
     * the last pass only measures, it does not clamp again.
     */
    public void uCallSizeRefresh() {
        if (sizesValid || refreshing) {
            return;
        }
        int form = lPeer();
        int index = lIndex();
        int currentTag = tag;
        String label;

        synchronized (Display.LCDUILock) {
            if (sizesValid) {
                return;
            }
            label = item.label;
            refreshing = true;
        }
        try {
            for (int pass = 0; pass < 3; pass++) {
                int generation;
                int lockedWidth;
                int lockedHeight;
                boolean remeasure = false;

                synchronized (Display.LCDUILock) {
                    if (lPeer() != form || lIndex() != index
                        || tag != currentTag) {
                        sizesValid = false;
                        return;
                    }
                    lockedWidth = item.lockedWidth;
                    lockedHeight = item.lockedHeight;
                    generation = sizeGeneration;
                }

                if (form != 0 && index >= 0 && currentTag != 0) {
                    int packed = FormPeer.itemInsets0(form);
                    if (packed >= 0) {
                        margin = (packed >>> 16) & 0xff;
                        border = (packed >>> 8) & 0xff;
                        gap = packed & 0xff;
                    }
                } else {
                    margin = 0;
                    border = 0;
                    gap = 0;
                }

                int contentHeightForWidth = -1;
                if (lockedHeight != -1) {
                    int inner = lockedWidth != -1
                        ? Math.max(0, lockedWidth - 2 * margin) : -1;
                    int labelHeight = labelHeight(inner, form, index,
                                                   currentTag, label);
                    contentHeightForWidth = Math.max
                        (0, lockedHeight - 2 * border - labelHeight -
                         (label == null || label.length() == 0 ? 0 : gap));
                }
                int minW = Math.max
                    (0, customItem.uGetContentSize(
                           CustomItem.SIZE_MIN_WIDTH, 0));
                int minH = Math.max
                    (0, customItem.uGetContentSize(
                           CustomItem.SIZE_MIN_HEIGHT, 0));
                int prefW = Math.max
                    (0, customItem.uGetContentSize(
                           CustomItem.SIZE_PREF_WIDTH,
                           contentHeightForWidth));
                int labelNatural = labelWidth(form, index, currentTag, label);
                int contentWidthForHeight = lockedWidth != -1
                    ? Math.max(0, lockedWidth - 2 * (margin + border))
                    : Math.max(prefW, labelNatural);
                int prefH = Math.max
                    (0, customItem.uGetContentSize(
                           CustomItem.SIZE_PREF_HEIGHT,
                           contentWidthForHeight));
                int natural = Math.max(prefW, labelNatural);
                int totalWidth = lockedWidth != -1
                    ? lockedWidth : natural + 2 * (margin + border);
                int labelHeight = labelHeight
                    (Math.max(0, totalWidth - 2 * margin), form, index,
                     currentTag, label);
                int labelTotal = label == null || label.length() == 0
                    ? 0 : labelHeight + gap;
                int newMinimumWidth = Math.max(minW, labelNatural) +
                    2 * (margin + border);
                int newMinimumHeight = minH + 2 * border + labelTotal;

                synchronized (Display.LCDUILock) {
                    if (generation != sizeGeneration || lPeer() != form
                        || lIndex() != index || tag != currentTag) {
                        /* The item or its generation changed during the call. */
                        sizesValid = false;
                        return;
                    }
                    /* The policy owner needs the measured minimum. */
                    minimumWidth = newMinimumWidth;
                    minimumHeight = newMinimumHeight;
                    if (pass < 2
                        && (item.userPreferredWidth != -1
                            || item.userPreferredHeight != -1)) {
                        int oldWidth = item.lockedWidth;
                        int oldHeight = item.lockedHeight;

                        customItem.lUpdateLockedSize();
                        if (item.lockedWidth != oldWidth
                            || item.lockedHeight != oldHeight) {
                            /* The effective lock changed; measure at it. */
                            remeasure = true;
                        }
                    }
                    if (!remeasure) {
                        contentMinWidth = minW;
                        contentMinHeight = minH;
                        contentPrefWidth = prefW;
                        contentPrefHeight = prefH;
                        contentSizesValid = true;
                        /* The minimum is the actual content minimum plus
                           label and insets, never the application's locked
                           width. */
                        preferredWidth = totalWidth;
                        preferredHeight = lockedHeight != -1 ? lockedHeight
                            : prefH + 2 * border + labelTotal;
                        sizesValid = true;
                    }
                }
                if (!remeasure) {
                    return;
                }
            }
            /*
             * The clamp did not settle in the bounded passes; leave the
             * cache stale so a later invalidate or show retries instead of
             * publishing a lock/grant mismatch.
             */
            synchronized (Display.LCDUILock) {
                sizesValid = false;
            }
        } finally {
            synchronized (Display.LCDUILock) {
                refreshing = false;
            }
        }
    }

    private int labelWidth(int form, int index, int currentTag, String label) {
        if (form != 0 && index >= 0 && currentTag != 0) {
            int packed = FormPeer.customLabelSize0(form, index, currentTag,
                                                   -1);
            if (packed >= 0) {
                return packed >>> 16;
            }
        }
        return label == null || label.length() == 0 ? 0
            : Font.getDefaultFont().stringWidth(label);
    }

    private int labelHeight(int maxWidth, int form, int index, int currentTag,
                            String label) {
        if (label == null || label.length() == 0) {
            return 0;
        }
        if (form != 0 && index >= 0 && currentTag != 0) {
            int packed = FormPeer.customLabelSize0(form, index, currentTag,
                                                   maxWidth);
            if (packed >= 0) {
                return packed & 0xffff;
            }
        }
        Font font = Font.getDefaultFont();
        int width = font.stringWidth(label);
        if (maxWidth <= 0 || width <= maxWidth) {
            return font.getHeight();
        }
        return font.getHeight() * ((width + maxWidth - 1) / maxWidth);
    }

    /** Updates the native row after a size refresh; caller holds no lock. */
    void lUpdatePeerAfterSize() {
        synchronized (Display.LCDUILock) {
            lApplyPeerLayout(lPeer(), lIndex());
            invalidatePeer();
        }
    }

    int lAppendPeer(int form) {
        if (!contentSizesValid) {
            /*
             * The public API pre-pass (Item getter, setPreferredSize or
             * Form insert/set) or the Form show pass refreshes the sizes
             * first. Without them the row must not be created with 0.
             */
            FormPeer.log("custom item has no measured size; hidden");
            return -1;
        }
        tag = newTag();
        shown = false;
        showAfterHide = false;
        return FormPeer.appendCustom0(form, item.label, tag,
                                      FormPeer.itemLayout(item.layout, false),
                                      contentPrefWidth,
                                      Math.max(1, contentPrefHeight));
    }

    void lApplyPeerLayout(int form, int index) {
        if (form == 0 || index < 0 || tag == 0) {
            return;
        }
        FormPeer.setItemLayout0(form, index,
                                FormPeer.itemLayout(item.layout, false));
        FormPeer.setCustomSize0(form, index, tag, contentPrefWidth,
                                Math.max(1, contentPrefHeight));
        FormPeer.setCustomLockedSize0(form, index, tag, item.lockedWidth,
                                      item.lockedHeight);
    }

    /**
     * The row no longer exists. The native hide event may not reach a row
     * that was already removed, so the application's hideNotify is queued
     * through Display.callSerially(), outside LCDUILock.
     */
    void lPeerGone(Screen oldOwner) {
        if (oldOwner != null
            && oldOwner.displayableLF instanceof FormLFImpl) {
            FormLFImpl form = (FormLFImpl) oldOwner.displayableLF;

            hideDisplay = form.currentDisplay != null
                ? form.currentDisplay : form.lastDisplay;
        }
        lPeerGone();
    }

    void lPeerGone() {
        if (shown) {
            shown = false;
            hidePending = true;
            scheduleHide();
        }
        image = null;
        contentGraphics = null;
        contentWidth = -1;
        contentHeight = -1;
        tag = 0;
        sizesValid = false;
        sizeGeneration++;
    }

    private void scheduleHide() {
        FormLFImpl form = lForm();
        final Display display = hideDisplay != null ? hideDisplay
            : form == null ? null : form.currentDisplay != null
                ? form.currentDisplay : form.lastDisplay;

        hideDisplay = null;
        if (display == null) {
            /* The row was never shown: there is no hide callout to lose. */
            hidePending = false;
            return;
        }
        display.callSerially(new Runnable() {
            public void run() {
                hideNow();
            }
        });
    }

    private void hideNow() {
        if (!hidePending) {
            return;
        }
        hidePending = false;
        try {
            synchronized (Display.calloutLock) {
                customItem.hideNotify();
            }
            if (showAfterHide) {
                showAfterHide = false;
                lCustomShow();
                invalidatePeer();
            }
        } catch (Throwable t) {
            Display.handleThrowable(t);
        }
    }

    /** The runtime reports a row that is now at least partly visible. */
    void lCustomShow() {
        if (hidePending) {
            showAfterHide = true;
            return;
        }
        if (shown) {
            return;
        }
        shown = true;
        try {
            synchronized (Display.calloutLock) {
                customItem.showNotify();
            }
        } catch (Throwable t) {
            Display.handleThrowable(t);
        }
    }

    /** The runtime reports a row that is now fully invisible. */
    void lCustomHide() {
        showAfterHide = false;
        if (!shown) {
            return;
        }
        shown = false;
        try {
            synchronized (Display.calloutLock) {
                customItem.hideNotify();
            }
        } catch (Throwable t) {
            Display.handleThrowable(t);
        }
    }

    /** The containing Form became invisible; hide outside LCDUILock. */
    void lFormHidden() {
        if (shown) {
            shown = false;
            hidePending = true;
            scheduleHide();
        }
    }

    /* ---- paint and repaint -------------------------------------------- */

    private void invalidatePeer() {
        int form = lPeer();
        int index = lIndex();
        if (form != 0 && index >= 0 && tag != 0) {
            FormPeer.invalidateCustom0(form, index, tag);
        }
    }

    /**
     * The original request is still pending, not cancelled, on the same row
     * generation and with the expected content grant. Application callbacks
     * may scroll, hide and re-show the row; the native cancelled bit stays
     * set even when the geometry becomes identical again.
     */
    private boolean paintRequestActive(int requestTag, int packed) {
        int form = lPeer();
        int index = lIndex();

        if (form == 0 || index < 0 || tag != requestTag) {
            return false;
        }
        if (FormPeer.customPaintState0(form, index, requestTag) != 1
            || !FormPeer.customIsVisible0(form, index, requestTag)) {
            return false;
        }
        return packed < 0
            || FormPeer.customContentSize0(form, index, requestTag) == packed;
    }

    /**
     * Publishes the painted image in the same lock that re-resolves the live
     * row. No application callout runs between this check and the native
     * copy, and a queued index that a paint callback invalidated cannot name
     * the neighbouring row. Returns the lCustomPaint outcome.
     */
    private int publishPaint(int requestTag, int packed, Image image) {
        synchronized (Display.LCDUILock) {
            int form = lPeer();
            int index = lIndex();

            if (form == 0 || index < 0 || tag != requestTag) {
                return 0;
            }
            if (FormPeer.customPaintState0(form, index, requestTag) != 1
                || !FormPeer.customIsVisible0(form, index, requestTag)
                || FormPeer.customContentSize0(form, index, requestTag)
                    != packed) {
                return 0;
            }
            return FormPeer.setCustomImage0(form, index, requestTag,
                                            image.getImageData()) ? 1 : 2;
        }
    }

    /**
     * The runtime granted content pixels. Runs on the runtime thread
     * outside LCDUILock; the application's paint() may run here.
     */
    void lCustomPaint(int requestTag, int indexHint) {
        int form = lPeer();
        int index = indexHint;
        int state;
        int outcome = 0;
        final int cancel = 0;
        final int paintedOutcome = 1;
        final int errorOutcome = 2;

        if (form == 0 || requestTag == 0) {
            return;
        }
        state = FormPeer.customPaintState0(form, indexHint, requestTag);
        if (state == 2) {
            /* Hidden while the request was queued: cancel without paint. */
            form = lPeer();
            index = lIndex();
            if (form != 0 && index >= 0 && tag == requestTag) {
                FormPeer.customPaintDone0(form, index, requestTag, false);
            }
            return;
        }
        if (state != 1 || requestTag != tag) {
            return;
        }

        try {
            if (!sizesValid) {
                uCallSizeRefresh();
            }
            /* Every callout re-resolves the row and its pending state. */
            if (!paintRequestActive(requestTag, -1)) {
                outcome = cancel;
                return;
            }
            form = lPeer();
            index = lIndex();
            lApplyPeerLayout(form, index);
            if (!FormPeer.customIsVisible0(form, index, requestTag)) {
                outcome = cancel;
                return;
            }
            if (hidePending) {
                showAfterHide = true;
                outcome = cancel;
                return;
            }

            int packed = FormPeer.customContentSize0(form, index, requestTag);
            if (packed < 0) {
                outcome = cancel;
                return;
            }
            int width = packed >>> 16;
            int height = packed & 0xffff;
            if (width <= 0 || height <= 0) {
                outcome = cancel;
                return;
            }

            lCustomShow();
            if (!paintRequestActive(requestTag, packed)) {
                outcome = cancel;
                return;
            }
            form = lPeer();
            index = lIndex();
            if (image == null
                || image.getWidth() != width || image.getHeight() != height) {
                image = Image.createImage(width, height);
                contentGraphics = image.getGraphics();
            }
            if (contentWidth != width || contentHeight != height) {
                contentWidth = width;
                contentHeight = height;
                synchronized (Display.calloutLock) {
                    customItem.sizeChanged(width, height);
                }
                if (!paintRequestActive(requestTag, packed)) {
                    outcome = cancel;
                    return;
                }
            }
            form = lPeer();
            index = lIndex();
            Graphics g = contentGraphics;
            /* A fresh origin, clip, colours and font for every callback. */
            g.reset();
            g.setClip(0, 0, width, height);
            g.setColor(Theme.getColor(Display.COLOR_BACKGROUND));
            g.fillRect(0, 0, width, height);
            g.setColor(0);
            g.setFont(Font.getDefaultFont());
            g.setStrokeStyle(Graphics.SOLID);
            g.setAlpha(255);
            synchronized (Display.calloutLock) {
                customItem.paint(g, width, height);
            }
            /*
             * The paint callout may have inserted a row before this one;
             * publish at the live index that the same locked check
             * authorizes, never at the queued hint captured earlier.
             */
            outcome = publishPaint(requestTag, packed, image);
        } catch (Throwable t) {
            Display.handleThrowable(t);
            outcome = errorOutcome;
        } finally {
            /*
             * Acknowledge the original request generation exactly once. A
             * delete and reappend during a callback has a new tag; the old
             * row released its request, so completing the new one would
             * strand it. A throwing paint is a terminal error: it leaves
             * the row dirty but does not retry without a new invalidate.
             */
            form = lPeer();
            index = lIndex();
            if (form != 0 && index >= 0 && tag == requestTag) {
                if (outcome == paintedOutcome) {
                    FormPeer.customPaintDone0(form, index, requestTag, true);
                } else if (outcome == errorOutcome) {
                    FormPeer.customPaintFailed0(form, index, requestTag);
                } else {
                    FormPeer.customPaintDone0(form, index, requestTag, false);
                }
            }
        }
    }

    public void lRepaint() {
        invalidatePeer();
    }

    public void lRepaint(int x, int y, int w, int h) {
        /* The content is one image; a partial request repaints it whole. */
        invalidatePeer();
    }

    public void lInvalidate() {
        invalidateSizes();
        invalidatePeer();
        FormLFImpl form = lForm();
        if (form != null) {
            form.lRequestInvalidate();
        }
    }

    /* ---- sizing -------------------------------------------------------- */

    public void lSetLabel(String label) {
        super.lSetLabel(label);
        invalidateTotals();
    }

    public int lGetPreferredWidth(int h) {
        return preferredWidth;
    }

    public int lGetPreferredHeight(int w) {
        return preferredHeight;
    }

    public int lGetMinimumWidth() {
        return minimumWidth;
    }

    public int lGetMinimumHeight() {
        return minimumHeight;
    }

    /**
     * A new lock changes the content width used by the dependent preferred
     * height. Recompute outside LCDUILock on the existing invalidate pass;
     * the locked width itself is applied now.
     */
    public void lSetPreferredSize(int width, int height) {
        invalidateSizes();
        lApplyPeerLayout(lPeer(), lIndex());
        FormLFImpl form = lForm();
        if (form != null) {
            form.lRequestInvalidate();
        }
    }

    /* ---- interaction --------------------------------------------------- */

    public int lGetInteractionModes() {
        /* No optional key, pointer or internal-traversal events. */
        return 0;
    }
}
