/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * fplinux-phoneme LCDUI look and feel: the natives of Form and TextBox peers
 * (port/lf-form/fplinux-pm-lf-form.c), which map onto libfplinux-ui forms and
 * text boxes. A screen is the peer handle of DisplayableLFImpl.nativeId; an
 * item is its index, which always equals the item's index in the Form,
 * because an item without a native counterpart takes a hidden placeholder.
 * Without the runtime (headless) every native does nothing and returns 0,
 * -1, false or null, so the Java model stays the only state.
 */
package javax.microedition.lcdui;

final class FormPeer {

    /* PEER_CHANGED subtypes (FACTORY.md section 4). */
    static final int PEER_ITEM_CHANGED = 1;
    /* An item command: index = stable item identity, hint = registration and slot. */
    static final int PEER_ITEM_COMMAND = 16;
    /* A custom row needs pixels: index = item, hint = its generation tag. */
    static final int PEER_ITEM_PAINT = 32;
    /* A custom row became visible/invisible: hint = its generation tag. */
    static final int PEER_ITEM_SHOW = 33;
    static final int PEER_ITEM_HIDE = 34;

    /* Generic item layout bits of fplinux-ui-screen.h. */
    static final int ITEM_NEWLINE_BEFORE = 1 << 0;
    static final int ITEM_NEWLINE_AFTER = 1 << 1;
    static final int ITEM_INLINE = 1 << 2;
    static final int ITEM_EXPAND = 1 << 3;
    static final int ITEM_ALIGN_LEFT = 1 << 4;
    static final int ITEM_ALIGN_CENTER = 1 << 5;
    static final int ITEM_ALIGN_RIGHT = 1 << 6;

    /* enum fplinux_ui_text_constraint */
    static final int TEXT_ANY = 0;
    static final int TEXT_NUMERIC = 1;
    static final int TEXT_DECIMAL = 2;
    static final int TEXT_PHONE = 3;
    static final int TEXT_PASSWORD = 0x10000;
    static final int TEXT_UNEDITABLE = 0x20000;

    /* enum fplinux_ui_choice_kind */
    static final int CHOICE_EXCLUSIVE = 0;
    static final int CHOICE_MULTIPLE = 1;
    static final int CHOICE_POPUP = 2;

    /* enum fplinux_ui_date_mode */
    static final int DATE = 0;
    static final int TIME = 1;
    static final int DATE_TIME = 2;

    private FormPeer() {
    }

    /**
     * The runtime constraint of a MIDP TextField constraint. EMAILADDR and
     * URL take ANY; SENSITIVE, NON_PREDICTIVE and the INITIAL_CAPS modifiers
     * have no runtime counterpart.
     */
    static int textConstraint(int constraints) {
        int type;
        switch (constraints & TextField.CONSTRAINT_MASK) {
        case TextField.NUMERIC:
            type = TEXT_NUMERIC;
            break;
        case TextField.DECIMAL:
            type = TEXT_DECIMAL;
            break;
        case TextField.PHONENUMBER:
            type = TEXT_PHONE;
            break;
        default:
            type = TEXT_ANY;
            break;
        }
        if ((constraints & TextField.PASSWORD) != 0) {
            type |= TEXT_PASSWORD;
        }
        if ((constraints & TextField.UNEDITABLE) != 0) {
            type |= TEXT_UNEDITABLE;
        }
        return type;
    }

    static void log(String text) {
        System.out.println("[lcdui] form: " + text);
    }

    /** Translate MIDP layout directives to the runtime's generic bits. */
    static int itemLayout(int layout, boolean inline) {
        int result = 0;
        if ((layout & Item.LAYOUT_NEWLINE_BEFORE) != 0) {
            result |= ITEM_NEWLINE_BEFORE;
        }
        if ((layout & Item.LAYOUT_NEWLINE_AFTER) != 0) {
            result |= ITEM_NEWLINE_AFTER;
        }
        if ((layout & Item.LAYOUT_EXPAND) != 0) {
            result |= ITEM_EXPAND;
        }
        switch (layout & (Item.LAYOUT_LEFT | Item.LAYOUT_RIGHT)) {
        case Item.LAYOUT_RIGHT:
            result |= ITEM_ALIGN_RIGHT;
            break;
        case Item.LAYOUT_CENTER:
            result |= ITEM_ALIGN_CENTER;
            break;
        case Item.LAYOUT_LEFT:
            result |= ITEM_ALIGN_LEFT;
            break;
        default:
            break;
        }
        if (inline) {
            result |= ITEM_INLINE;
        }
        return result;
    }

    /* Screens: an unstacked peer, 0 headless or on failure. */
    static native int createForm0(String title);
    static native int createTextBox0(String title, String text, int maxChars,
                                     int constraint);

    /* Items: each append returns the new item's index, -1 on failure. */
    static native int appendString0(int form, String label, String text);
    static native int appendTextField0(int form, String label, String text,
                                       int maxChars, int constraint);
    static native int appendChoice0(int form, String label, int kind,
                                    String[] choices, int count);
    static native int appendGauge0(int form, String label, int minimum,
                                   int maximum, int value,
                                   boolean interactive);
    /* Wall-clock time in the system time zone; month 0-11. */
    static native int appendDate0(int form, String label, int mode, int year,
                                  int month, int day, int hour, int minute);
    static native int appendImage0(int form, String label,
                                   ImageData image);
    /* A hidden empty item that keeps the indices of an unsupported item. */
    static native int appendPlaceholder0(int form);
    /*
     * An application-drawn row; tag identifies this item generation.
     * layout is a combination of ITEM_* bits, width/height are the
     * requested content size (-1 for automatic).
     */
    static native int appendCustom0(int form, String label, int tag,
                                    int layout, int width, int height);
    static native boolean setCustomImage0(int form, int index, int tag,
                                          ImageData image);
    static native boolean setCustomSize0(int form, int index, int tag,
                                         int width, int height);
    static native boolean invalidateCustom0(int form, int index, int tag);
    /* The granted content size, width << 16 | height; -1 on failure. */
    static native int customContentSize0(int form, int index, int tag);
    static native boolean setCustomLockedSize0(int form, int index, int tag,
                                               int totalWidth,
                                               int totalHeight);
    static native boolean customIsVisible0(int form, int index, int tag);
    /* 0 none, 1 active, 2 cancelled by a hide; -1 invalid. */
    static native int customPaintState0(int form, int index, int tag);
    static native boolean customPaintDone0(int form, int index, int tag,
                                          boolean painted);
    /* Terminal paint error: keep the row dirty, do not retry by itself. */
    static native boolean customPaintFailed0(int form, int index, int tag);

    /* Opt-in MIDP row flow; the form keeps one item per row without it. */
    static native void setFormFlow0(int form, boolean flow);
    static native void setItemLayout0(int form, int index, int layout);
    static native void setItemSize0(int form, int index, int width,
                                    int height);
    /* Total measured size, width << 16 | height; -1 on failure. */
    static native int itemPreferredSize0(int form, int index, int maxWidth);
    /* Native label size of the custom row with this tag; -1 on failure. */
    static native int customLabelSize0(int form, int index, int tag,
                                       int maxWidth);

    static native boolean moveItem0(int form, int from, int to);
    static native void deleteItem0(int form, int index);
    static native void deleteAll0(int form);
    static native int getFocus0(int form);
    static native void setFocus0(int form, int index);
    /* Item.PLAIN, HYPERLINK and BUTTON equal enum fplinux_ui_appearance. */
    static native boolean setAppearance0(int form, int index, int appearance);
    /* type is a LFNative.CMD_* value; version is the LF registration. */
    static native boolean addItemCommand0(int form, int index, int id,
                                          int type, String label,
                                          int priority, int version);
    static native void removeItemCommand0(int form, int index, int id);
    /* The stored item's identity in its form; 0 when it has none. */
    static native int itemIdentity0(int form, int index);
    /* margin << 16 | border << 8 | gap; -1 without a form profile. */
    static native int itemInsets0(int form);

    static native boolean setString0(int form, int index, String text);
    static native String getText0(int form, int index);
    static native boolean setText0(int form, int index, String text);
    static native boolean setConstraint0(int form, int index, int constraint);
    static native int getChoice0(int form, int index);
    static native void setChoice0(int form, int index, int choice);
    static native boolean isChosen0(int form, int index, int choice);
    static native void setChosen0(int form, int index, int choice,
                                  boolean chosen);
    static native int getValue0(int form, int index);
    static native void setValue0(int form, int index, int value);
    /* Fills year, month (0-11), day, hour and minute; false without a value. */
    static native boolean getDate0(int form, int index, int[] fields);
    static native void setDate0(int form, int index, int year, int month,
                                int day, int hour, int minute);

    static native String getBoxText0(int box);
    static native boolean setBoxText0(int box, String text);
    static native boolean setBoxConstraint0(int box, int constraint);
}
