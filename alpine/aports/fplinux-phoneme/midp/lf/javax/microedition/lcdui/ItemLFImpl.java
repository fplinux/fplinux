/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * fplinux-phoneme LCDUI look and feel: base of the Form items. The runtime
 * owns the native row for the item's index; layout directives and preferred
 * sizes are translated to the native form, and CustomItem sizes come from
 * the cached unlocked measurement. The Java model holds the state; the peer
 * is updated whenever it exists, and the user's changes are copied back into
 * the model when the runtime reports them, before a command runs and before
 * the peer is deleted.
 */
package javax.microedition.lcdui;

abstract class ItemLFImpl implements ItemLF {

    Item item;

    /* Item commands on the current peer, with ids 0 .. peerCommands - 1. */
    int peerCommands;
    /* The native row's stable identity and the command registration. */
    private int peerIdentity;
    private int peerCommandVersion;

    ItemLFImpl(Item item) {
        this.item = item;
    }

    /* ---- the native item ---------------------------------------------- */

    /** The look and feel of the Form showing this item, or null. */
    FormLFImpl lForm() {
        Screen s = item.owner;
        if (s instanceof Form && s.displayableLF instanceof FormLFImpl) {
            return (FormLFImpl) s.displayableLF;
        }
        return null;
    }

    /** The owner's form peer, 0 without one. */
    int lPeer() {
        FormLFImpl f = lForm();
        return f == null ? 0 : f.nativeId;
    }

    /** The item's index in its Form, -1 outside a Form. */
    int lIndex() {
        FormLFImpl f = lForm();
        return f == null ? -1 : f.lIndexOf(item);
    }

    /** Appends the native counterpart to a form peer: its index, or -1. */
    abstract int lAppendPeer(int form);

    /** Whether this item may share a row with adjacent items in a Form. */
    boolean lCanInline() {
        return false;
    }

    /**
     * Sends the item's layout directives and locked size to its row. The
     * runtime's flow policy decides which items really share a row.
     */
    void lApplyPeerLayout(int form, int index) {
        if (form == 0 || index < 0) {
            return;
        }
        FormPeer.setItemLayout0(form, index,
                                FormPeer.itemLayout(item.layout, lCanInline()));
        FormPeer.setItemSize0(form, index, item.lockedWidth,
                              item.lockedHeight);
    }

    /**
     * The item no longer has a row: a CustomItem leaves its interaction
     * state here. Default items have nothing to release.
     */
    void lPeerGone() {
    }

    /** The item left oldOwner; a CustomItem keeps that Form's display. */
    void lPeerGone(Screen oldOwner) {
        lPeerGone();
    }

    /**
     * Copies the user's changes in the peer into the model; true when the
     * model changed.
     */
    boolean lSyncFromPeer(int form, int index) {
        return false;
    }

    /**
     * The runtime reported a change by the user: copies it into the model;
     * true to notify the ItemStateListener. The runtime reports only user
     * changes, and an earlier getter may already have copied this one, so
     * every report notifies (as upstream lfplatform does).
     */
    boolean lPeerChanged(int form, int index) {
        lSyncFromPeer(form, index);
        return true;
    }

    /** Copies the peer's state into the model when there is a peer. */
    void lSync() {
        int form = lPeer();
        int index = lIndex();
        if (form != 0 && index >= 0) {
            lSyncFromPeer(form, index);
        }
    }

    /**
     * Replaces the native item, for a change the runtime cannot make in
     * place. sync first keeps the user's unsaved input; a structural model
     * change must not, because the peer no longer matches the model.
     */
    void lRebuildPeer(boolean sync) {
        FormLFImpl f = lForm();
        if (f != null) {
            f.lRebuildItem(item, sync);
        }
    }

    /* ---- item commands -------------------------------------------------- */

    void lAddPeerCommands(int form, int index) {
        FormLFImpl f = lForm();
        peerCommandVersion = (peerCommandVersion + 1) & 0x7fff;
        if (peerCommandVersion == 0) {
            peerCommandVersion = 1;
        }
        for (int i = 0; i < item.numCommands; i++) {
            Command c = item.commands[i];
            // The runtime gives OK to the first item command by priority.
            int priority = c == item.defaultCommand
                ? Integer.MIN_VALUE : c.getPriority();
            FormPeer.addItemCommand0(form, index, i, f.lPeerCommandType(c),
                                     DisplayableLFImpl.commandLabel(c),
                                     priority, peerCommandVersion);
        }
        peerCommands = item.numCommands;
    }

    /** Sets the native row identity after it is appended or moved. */
    void lSetPeerIdentity(int form, int index) {
        peerIdentity = FormPeer.itemIdentity0(form, index);
    }

    /** The native row identity in the current Form; 0 without one. */
    int peerIdentity() {
        return peerIdentity;
    }

    /** The current item-command registration generation. */
    int peerCommandVersion() {
        return peerCommandVersion;
    }

    private void lUpdatePeerCommands() {
        int form = lPeer();
        int index = lIndex();
        if (form == 0 || index < 0) {
            return;
        }
        for (int i = 0; i < peerCommands; i++) {
            FormPeer.removeItemCommand0(form, index, i);
        }
        lAddPeerCommands(form, index);
        lApplyPeerLayout(form, index);
    }

    /** The item command with a native id, or null. */
    Command lPeerCommand(int id) {
        return id >= 0 && id < item.numCommands ? item.commands[id] : null;
    }

    /* ---- ItemLF ------------------------------------------------------------ */

    int contentHeight() {
        int line = Font.getDefaultFont().getHeight();
        return item.label != null && item.label.length() > 0 ? 2 * line : line;
    }

    public int lGetPreferredWidth(int h) {
        if (item.lockedWidth != -1) {
            return item.lockedWidth;
        }
        FormLFImpl f = lForm();
        return f != null ? f.lGetWidth() : Display.WIDTH;
    }

    public int lGetPreferredHeight(int w) {
        return item.lockedHeight != -1 ? item.lockedHeight : contentHeight();
    }

    public int lGetMinimumWidth() {
        return 0;
    }

    public int lGetMinimumHeight() {
        return 0;
    }

    public void lSetLabel(String label) {
        lRebuildPeer(true);
    }

    public void lSetLayout(int layout) {
        lApplyPeerLayout(lPeer(), lIndex());
    }

    public void lAddCommand(Command cmd, int i) {
        lUpdatePeerCommands();
    }

    public void lRemoveCommand(Command cmd, int i) {
        lUpdatePeerCommands();
    }

    public void lSetPreferredSize(int width, int height) {
        lApplyPeerLayout(lPeer(), lIndex());
    }

    public void lSetDefaultCommand(Command cmd, int i) {
        lUpdatePeerCommands();
    }

    public void lSetOwner(Screen oldOwner) {
        /*
         * Form.set() and Item.itemDeleted() notify the old owner before the
         * row is rebuilt or deleted. A CustomItem releases its generation
         * and visibility state here; ordinary items have nothing to keep.
         */
        if (oldOwner != null && item.owner == null) {
            lPeerGone(oldOwner);
        }
    }

    public void lCommitPendingInteraction() {
        lSync();
    }

    public boolean isRequestedSizesValid() {
        return true;
    }
}
