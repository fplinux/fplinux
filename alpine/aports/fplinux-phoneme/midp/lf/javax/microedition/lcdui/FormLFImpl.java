/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * fplinux-phoneme LCDUI look and feel: Form on a libfplinux-ui form. The
 * runtime owns the rows, row flow, labels, focus and scrolling; an item
 * keeps its index in the Form. User changes come back as PEER_CHANGED
 * events and reach the ItemStateListener. Item commands carry the native
 * item identity and command registration. CustomItem size callbacks run
 * from the unlocked Form show/invalidate passes, never while this LF holds
 * LCDUILock. The focused item survives a rebuilt peer.
 */
package javax.microedition.lcdui;

class FormLFImpl extends DisplayableLFImpl implements FormLF {

    Form form;

    /* The item to focus when the peer is (re)built, or null. */
    private Item focusItem;

    FormLFImpl(Form form) {
        super(form);
        this.form = form;
    }

    String describe() {
        StringBuffer b = new StringBuffer(" items=").append(form.numOfItems);
        if (LFNative.HEADLESS) {
            // Without a screen the log names each item, with a StringItem's text.
            for (int i = 0; i < form.numOfItems; i++) {
                Item item = form.items[i];
                String type = StubLog.name(item);
                b.append(" [").append(type.substring(type.lastIndexOf('.') + 1))
                    .append(' ').append(StubLog.quote(item.label));
                if (item instanceof StringItem) {
                    b.append(' ').append(StubLog.quote(((StringItem) item).str));
                }
                b.append(']');
            }
        }
        return b.toString();
    }

    int lIndexOf(Item item) {
        for (int i = 0; i < form.numOfItems; i++) {
            if (form.items[i] == item) {
                return i;
            }
        }
        return -1;
    }

    /* ---- the peer ------------------------------------------------------- */

    /**
     * Refreshes every CustomItem's cached size outside LCDUILock, then
     * writes it to the native rows. The rows only read the cache.
     */
    private void uRefreshCustomSizes(boolean force) {
        CustomItemLFImpl[] items;
        int count = 0;

        synchronized (Display.LCDUILock) {
            items = new CustomItemLFImpl[form.numOfItems];
            for (int i = 0; i < form.numOfItems; i++) {
                ItemLFImpl lf = (ItemLFImpl) form.items[i].itemLF;
                if (lf instanceof CustomItemLFImpl) {
                    items[count++] = (CustomItemLFImpl) lf;
                }
            }
        }
        for (int i = 0; i < count; i++) {
            if (force) {
                items[i].invalidateSizes();
            }
            items[i].uCallSizeRefresh();
            items[i].lUpdatePeerAfterSize();
        }
    }

    /**
     * An Alert's return Form becomes the base without its own uCallShow(),
     * so measure its CustomItems before the first peer is built. Called
     * outside LCDUILock.
     */
    void uPreparePeer() {
        uRefreshCustomSizes(false);
    }

    /** With the rows present, the native label/inset metrics are known. */
    void uCallShown() {
        uRefreshCustomSizes(true);
    }

    public void uCallInvalidate() {
        uRefreshCustomSizes(false);
        super.uCallInvalidate();
    }

    void createNativeResource() {
        nativeId = FormPeer.createForm0(lPeerTitle());
        if (nativeId == 0) {
            return;
        }
        /*
         * LCDUI selects MIDP row flow; an ordinary native form keeps one
         * item per row. The runtime still owns every row, label and index.
         */
        FormPeer.setFormFlow0(nativeId, true);
        for (int i = 0; i < form.numOfItems; i++) {
            lAppendItemPeer(form.items[i], i);
        }
        int focus = focusItem == null ? -1 : lIndexOf(focusItem);
        if (focus >= 0) {
            FormPeer.setFocus0(nativeId, focus);
        }
    }

    /*
     * A retained peer under an Alert keeps its native rows, so there is no
     * lCallHide() override: native visibility is the authority there. A
     * real replacement is handled here.
     */
    void lPeerDeleting() {
        int focus = FormPeer.getFocus0(nativeId);
        focusItem = focus >= 0 && focus < form.numOfItems
            ? form.items[focus] : null;
        lSyncItems();
        /*
         * The peer goes with every custom row, whatever hid the Form: an
         * Alert's return Form may never have been current, while a native
         * hide event queued for its rows may still be in flight. The app's
         * hideNotify is queued through Display.callSerially().
         */
        lHideCustomRows();
    }

    /** Hides custom rows when their Form peer is really going away. */
    private void lHideCustomRows() {
        for (int i = 0; i < form.numOfItems; i++) {
            ItemLFImpl lf = (ItemLFImpl) form.items[i].itemLF;
            if (lf instanceof CustomItemLFImpl) {
                ((CustomItemLFImpl) lf).lFormHidden();
            }
        }
    }

    /** Appends the item's row and moves it to index. */
    private void lAppendItemPeer(Item item, int index) {
        ItemLFImpl lf = (ItemLFImpl) item.itemLF;
        lf.peerCommands = 0;
        int row = lf.lAppendPeer(nativeId);
        if (row < 0) {
            FormPeer.log("item " + index + " (" + StubLog.name(item)
                         + ") has no native row; hidden");
            row = FormPeer.appendPlaceholder0(nativeId);
            if (row < 0) {
                FormPeer.log("out of memory: rows after " + index
                             + " are misplaced");
                return;
            }
        }
        if (row != index) {
            FormPeer.moveItem0(nativeId, row, index);
        }
        lf.lSetPeerIdentity(nativeId, index);
        if (lf instanceof CustomItemLFImpl) {
            /* The totals now have a native label/inset context. */
            ((CustomItemLFImpl) lf).invalidateTotals();
        }
        lf.lAddPeerCommands(nativeId, index);
        lf.lApplyPeerLayout(nativeId, index);
    }

    /** Replaces an item's row in place, keeping its focus. */
    void lRebuildItem(Item item, boolean sync) {
        int index = lIndexOf(item);
        if (nativeId == 0 || index < 0) {
            return;
        }
        if (sync) {
            ((ItemLFImpl) item.itemLF).lSyncFromPeer(nativeId, index);
        }
        boolean focused = FormPeer.getFocus0(nativeId) == index;
        ((ItemLFImpl) item.itemLF).lPeerGone();
        FormPeer.deleteItem0(nativeId, index);
        lAppendItemPeer(item, index);
        if (focused) {
            FormPeer.setFocus0(nativeId, index);
        }
    }

    private void lSyncItems() {
        for (int i = 0; i < form.numOfItems; i++) {
            ((ItemLFImpl) form.items[i].itemLF).lSyncFromPeer(nativeId, i);
        }
    }

    public void lCommitPendingInteraction() {
        if (nativeId != 0) {
            lSyncItems();
        }
    }

    /** The runtime draws and scrolls the screen; Display skips the buffer. */
    public boolean uIsScrollNative() {
        return true;
    }

    /* ---- FormLF ---------------------------------------------------------- */

    public Item lGetCurrentItem() {
        return null;
    }

    public void uItemMakeVisible(Item item) {
        if (item == null) {
            // Display.setCurrent(form) passes null: keep the restored focus.
            return;
        }
        synchronized (Display.LCDUILock) {
            focusItem = item;
            int index = lIndexOf(item);
            if (nativeId != 0 && index >= 0) {
                FormPeer.setFocus0(nativeId, index);
            }
        }
    }

    public void lSet(int itemNum, Item item) {
        if (nativeId == 0) {
            return;
        }
        boolean focused = FormPeer.getFocus0(nativeId) == itemNum;
        FormPeer.deleteItem0(nativeId, itemNum);
        lAppendItemPeer(item, itemNum);
        if (focused) {
            FormPeer.setFocus0(nativeId, itemNum);
        }
    }

    public void lInsert(int itemNum, Item item) {
        if (nativeId != 0) {
            lAppendItemPeer(item, itemNum);
        }
    }

    public void lDelete(int itemNum, Item deletedItem) {
        if (focusItem == deletedItem) {
            focusItem = null;
        }
        if (deletedItem != null) {
            ((ItemLFImpl) deletedItem.itemLF).lPeerGone();
        }
        if (nativeId != 0) {
            FormPeer.deleteItem0(nativeId, itemNum);
        }
    }

    public void lDeleteAll() {
        focusItem = null;
        /*
         * Form.deleteAll() has already emptied form.items and numOfItems.
         * Each removed Item calls lSetOwner(null) outside LCDUILock, and
         * that hook releases its CustomItem row.
         */
        if (nativeId != 0) {
            FormPeer.deleteAll0(nativeId);
        }
    }

    public void uCallPeerStateChanged(int serial, int subType, int index,
                                      int hint) {
        Item changed = null;
        Item commandItem = null;
        Command command = null;
        ItemCommandListener listener = null;
        CustomItemLFImpl custom = null;
        int customTag = 0;
        int customIndex = -1;
        boolean customEvent = subType == FormPeer.PEER_ITEM_PAINT
            || subType == FormPeer.PEER_ITEM_SHOW
            || subType == FormPeer.PEER_ITEM_HIDE;

        synchronized (Display.LCDUILock) {
            if (serial == 0 || serial != peerSerial || nativeId == 0) {
                return;
            }
            if (customEvent) {
                /*
                 * The native index is only a hint: an insertion or move may
                 * already have changed it. The generation tag identifies
                 * the live row, so a queued result follows its item.
                 */
                for (int i = 0; i < form.numOfItems; i++) {
                    ItemLFImpl candidate =
                        (ItemLFImpl) form.items[i].itemLF;
                    if (candidate instanceof CustomItemLFImpl
                        && ((CustomItemLFImpl) candidate).tag() == hint) {
                        custom = (CustomItemLFImpl) candidate;
                        customIndex = i;
                        customTag = hint;
                        break;
                    }
                }
                if (custom == null) {
                    return;
                }
            } else {
                if (subType == FormPeer.PEER_ITEM_COMMAND) {
                    /*
                     * The runtime names the item by its stable identity and
                     * packs the command registration and slot into hint.
                     * A command queued before a move follows that item; one
                     * whose item or registration is gone is discarded.
                     */
                    int version = hint >>> 16;
                    int slot = hint & 0xffff;
                    for (int i = 0; i < form.numOfItems; i++) {
                        Item candidateItem = form.items[i];
                        ItemLFImpl candidate =
                            (ItemLFImpl) candidateItem.itemLF;
                        if (candidate.peerIdentity() != index) {
                            continue;
                        }
                        if (version != candidate.peerCommandVersion()) {
                            return;
                        }
                        Command commandObject = candidate.lPeerCommand(slot);
                        ItemCommandListener commandListener =
                            candidateItem.commandListener;
                        if (commandObject == null || commandListener == null) {
                            return;
                        }
                        command = commandObject;
                        listener = commandListener;
                        candidate.lCommitPendingInteraction();
                        commandItem = candidateItem;
                        break;
                    }
                } else {
                    if (index < 0 || index >= form.numOfItems) {
                        return;
                    }
                    Item item = form.items[index];
                    ItemLFImpl lf = (ItemLFImpl) item.itemLF;
                    if (subType == FormPeer.PEER_ITEM_CHANGED) {
                        if (lf.lPeerChanged(nativeId, index)) {
                            changed = item;
                        }
                    }
                }
            }
        }

        // SYNC NOTE: application code runs outside LCDUILock.
        if (custom != null) {
            if (subType == FormPeer.PEER_ITEM_PAINT) {
                custom.lCustomPaint(customTag, customIndex);
            } else if (subType == FormPeer.PEER_ITEM_SHOW) {
                custom.lCustomShow();
            } else {
                custom.lCustomHide();
            }
        }
        if (changed != null) {
            form.uCallItemStateChanged(changed);
        }
        if (commandItem != null) {
            try {
                synchronized (Display.calloutLock) {
                    listener.commandAction(command, commandItem);
                }
            } catch (Throwable t) {
                Display.handleThrowable(t);
            }
        }
    }
}
