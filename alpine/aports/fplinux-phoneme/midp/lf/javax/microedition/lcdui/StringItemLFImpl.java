/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * fplinux-phoneme LCDUI look and feel: StringItem as a read-only form row.
 * HYPERLINK and BUTTON become a link or a button, which the runtime makes
 * focusable while the item has commands (OK runs the first by priority, the
 * default command first). Fonts are the theme's (P2).
 */
package javax.microedition.lcdui;

class StringItemLFImpl extends ItemLFImpl implements StringItemLF {

    StringItem stringItem;

    StringItemLFImpl(StringItem stringItem) {
        super(stringItem);
        this.stringItem = stringItem;
    }

    int lAppendPeer(int form) {
        int index = FormPeer.appendString0(form, item.label, stringItem.str);
        if (index >= 0 && stringItem.appearanceMode != Item.PLAIN) {
            FormPeer.setAppearance0(form, index, stringItem.appearanceMode);
        }
        return index;
    }

    public void lSetText(String str) {
        int form = lPeer();
        int index = lIndex();
        if (form != 0 && index >= 0) {
            FormPeer.setString0(form, index, str);
            lApplyPeerLayout(form, index);
        }
    }

    public void lSetFont(Font font) {
        /* A preferred font is a hint; the native form keeps its theme font. */
    }

    public Font getDefaultFont() {
        return Font.getDefaultFont();
    }

    /** Plain, unlabelled, command-free text may share a MIDP row. */
    boolean lCanInline() {
        String text = stringItem.str;
        int alignment = item.layout & (Item.LAYOUT_LEFT | Item.LAYOUT_RIGHT);
        if (stringItem.appearanceMode != Item.PLAIN
            || (item.label != null && item.label.length() != 0)
            || item.numCommands != 0 || text == null || text.length() == 0
            || alignment == Item.LAYOUT_CENTER
            || alignment == Item.LAYOUT_RIGHT) {
            return false;
        }
        return text.indexOf('\n') < 0;
    }

    private static int textWidth(String text) {
        return text == null ? 0 : Font.getDefaultFont().stringWidth(text);
    }

    /** Lines of text at width, or the explicit newlines when width < 0. */
    private static int textLines(String text, int width) {
        Font font = Font.getDefaultFont();
        int lines = 1;
        int start = 0;
        if (text == null || text.length() == 0) {
            return 0;
        }
        for (int i = 0; i <= text.length(); i++) {
            if (i < text.length() && text.charAt(i) != '\n') {
                continue;
            }
            if (width <= 0) {
                if (i < text.length()) {
                    lines++;
                }
                start = i + 1;
                continue;
            }
            int lineStart = start;
            while (lineStart < i) {
                int end = lineStart;
                while (end < i
                       && textWidth(text.substring(lineStart, end + 1)) <= width) {
                    end++;
                }
                if (end == lineStart) {
                    end = lineStart + 1;
                }
                lineStart = end;
                if (lineStart < i) {
                    lines++;
                }
            }
            if (i < text.length()) {
                lines++;
            }
            start = i + 1;
        }
        return lines;
    }

    private int contentWidth() {
        String text = stringItem.str;
        Font font = Font.getDefaultFont();
        int widest = 0;
        int start = 0;
        if (text == null) {
            return 0;
        }
        for (int i = 0; i <= text.length(); i++) {
            if (i < text.length() && text.charAt(i) != '\n') {
                continue;
            }
            int width = font.stringWidth(text.substring(start, i));
            if (width > widest) {
                widest = width;
            }
            start = i + 1;
        }
        return widest;
    }

    private int labelHeight() {
        return item.label != null && item.label.length() != 0
            ? Font.getDefaultFont().getHeight() : 0;
    }

    private int labelWidth() {
        return item.label != null && item.label.length() != 0
            ? Font.getDefaultFont().stringWidth(item.label) : 0;
    }

    private int contentHeight(int width) {
        return textLines(stringItem.str, width)
            * Font.getDefaultFont().getHeight();
    }    /** The runtime's measured total size, or -1 without a native row. */
    private int measuredSize(int maxWidth) {
        int form = lPeer();
        int index = lIndex();
        if (form == 0 || index < 0) {
            return -1;
        }
        return FormPeer.itemPreferredSize0(form, index, maxWidth);
    }

    public int lGetPreferredWidth(int h) {
        if (item.lockedWidth != -1) {
            return item.lockedWidth;
        }
        int measured = measuredSize(-1);
        return measured < 0 ? Math.max(contentWidth(), labelWidth())
            : measured >>> 16;
    }

    public int lGetPreferredHeight(int w) {
        int measured;
        if (item.lockedHeight != -1) {
            return item.lockedHeight;
        }
        measured = measuredSize(w);
        return measured < 0
            ? contentHeight(w) + labelHeight()
            : measured & 0xffff;
    }

    public int lGetMinimumWidth() {
        String text = stringItem.str;
        Font font = Font.getDefaultFont();
        int widest = 1;
        if (text != null) {
            int start = 0;
            for (int i = 0; i <= text.length(); i++) {
                if (i < text.length() && text.charAt(i) != '\n'
                    && text.charAt(i) != ' ') {
                    continue;
                }
                int width = font.stringWidth(text.substring(start, i));
                if (width > widest) {
                    widest = width;
                }
                start = i + 1;
            }
        }
        return Math.max(widest, labelWidth());
    }

    public int lGetMinimumHeight() {
        return Font.getDefaultFont().getHeight()
            * Math.max(1, textLines(stringItem.str, -1)) + labelHeight();
    }
}
