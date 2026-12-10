// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.lfform;

import java.util.Timer;
import java.util.TimerTask;

import javax.microedition.lcdui.Alert;
import javax.microedition.lcdui.AlertType;
import javax.microedition.lcdui.Command;
import javax.microedition.lcdui.CustomItem;
import javax.microedition.lcdui.Display;
import javax.microedition.lcdui.Font;
import javax.microedition.lcdui.Form;
import javax.microedition.lcdui.Graphics;
import javax.microedition.lcdui.Item;
import javax.microedition.lcdui.ItemCommandListener;
import javax.microedition.lcdui.StringItem;
import javax.microedition.lcdui.TextField;
import javax.microedition.midlet.MIDlet;

/**
 * Runtime qualification of a native Form CustomItem on a real screen.
 *
 * The native Form owns the row, label, content rectangle, focus, scrolling
 * and item commands; this MIDlet only paints the content and reports what
 * MIDP delivers. Every stage prints a PM-NATIVE-CUSTOM line, so an external
 * controller can compare the ordered log and the captured frame. A paint
 * that sees anything other than a fresh Graphics state prints bad-*; a
 * missing stage prints nothing and the controller's deadline fails it.
 *
 * Stages that need a real key are announced: "ready page-down" (a separate
 * Form with a commandless CustomItem and plain Strings, so no item is
 * focusable; press the actual PAGE key), "ready page-up" and "ready command"
 * (the focused item command). The controller captures the stable frame after
 * "frame.ready", which a callSerially fence posts after the final paint; the
 * 120x80 lock is retained through the later moves. The Alert stage needs no
 * key: it accepts only a paint while Display.getCurrent() is that Alert,
 * logs "alert.published" from a post-paint fence, waits for the real return
 * Form to be current and painted ("alert.returned"), and only then runs the
 * controlled leave. A first-show size callback also proves it does not hold
 * LCDUILock: "lock.ok" or "bad-lock" comes from a bounded helper thread.
 */
public final class NativeCustomItemMIDlet extends MIDlet
    implements ItemCommandListener {

    private Display display;
    private Form form;
    private Painted custom;
    private StringItem other;
    private TextField lower;
    private Command run;
    private Timer timer;

    /* The first-created Form shown by an Alert (constructor path). */
    private Form earlyForm;
    private EarlyItem earlyItem;
    private Timer earlyTimer;
    private boolean earlyPainted;

    /* The page test uses a separate Form with no focusable items. */
    private Form pageForm;
    private PageItem pageItem;
    private boolean pageInitial;
    private boolean pageHidden;
    private boolean pageDone;
    private boolean mainStarted;

    private int lastPrefWidth = -1;
    private int lastPrefHeight = -1;
    private boolean throwPaint;
    private Timer recoveryTimer;
    private Alert alert;
    private boolean earlyLockArmed;
    private boolean earlyLockDone = true;
    private boolean mainLockArmed;
    private boolean mainLockDone = true;

    private static final int START = 0;
    private static final int INSERT_REPAINT = 1;
    private static final int AFTER_INSERT = 2;
    private static final int LOCK_PENDING = 3;
    private static final int AFTER_LOCKED = 4;
    private static final int RESIZE_80 = 5;
    private static final int RESIZE_120 = 6;
    private static final int PAINT_MUTATE = 8;
    private static final int MUTATE_WAIT = 9;
    private static final int MUTATE_DONE = 10;
    private static final int SCROLL_AWAY = 11;
    private static final int SCROLL_BACK = 12;
    private static final int AFTER_SCROLL = 13;
    private static final int DELETE_APPEND = 14;
    private static final int AFTER_DELETE_HIDE = 15;
    private static final int AFTER_DELETE_SHOW = 16;
    private static final int FORM_SET = 17;
    private static final int AFTER_SET_HIDE = 18;
    private static final int AFTER_SET_SHOW = 19;
    private static final int DELETE_ALL = 20;
    private static final int AFTER_ALL_HIDE = 21;
    private static final int AFTER_ALL_SHOW = 22;
    private static final int ALERT_WAIT = 23;
    private static final int ALERT_DONE = 24;
    private static final int COMMAND = 25;
    private static final int DONE = 26;
    private static final int THROW_WAIT = 27;
    private static final int THROW_DONE = 28;
    private static final int LEAVE_WAIT = 29;
    private static final int LEAVE_BACK = 30;
    private static final int LEAVE_DONE = 31;
    private static final int READY_WAIT = 32;
    private static final int READY_FENCE = 33;
    private static final int ALERT_PUBLISHED = 34;
    private static final int ALERT_RETURN_WAIT = 35;
    private static final int AFTER_SET_PAINT = 36;

    private int stage = START;
    private boolean firstPaint;
    private boolean commandSeen;
    private boolean sizeInvalidate;

    protected void startApp() {
        display = Display.getDisplay(this);
        Measure measure = new Measure();
        int measureMin;
        int measurePref;
        int measureClamp;

        /* The public size API is valid before the item is ever shown. */
        measureMin = measure.getMinimumWidth();
        measurePref = measure.getPreferredWidth();
        measure.setPreferredSize(4, -1);
        measureClamp = measure.getPreferredWidth();
        log("pre.min " + measureMin);
        log("pre.pref " + measurePref);
        log("pre.clamp " + measureClamp);
        if (measureMin < 16 || measurePref < 32 ||
                measureClamp != measure.getMinimumWidth() ||
                measureClamp < measureMin || measureClamp > measurePref) {
            log("bad-pre");
        }

        /*
         * The first Form is created with an Item array and shown from an
         * Alert. A public mutation after construction invalidates the cached
         * size, so the first base peer must measure it again; the row then
         * paints behind the Alert, and its hide/cleanup runs when the next
         * Form replaces that base.
         */
        earlyItem = new EarlyItem();
        earlyForm = new Form("Early", new Item[] { earlyItem });
        earlyForm.append(new StringItem(null, "early row"));
        earlyItem.setPreferredSize(80, -1);
        Alert earlyAlert = new Alert("First", "first", null,
                                     AlertType.INFO);
        earlyAlert.setTimeout(1000);
        /* Arm only at the first Alert return-Form show boundary. */
        earlyLockArmed = true;
        earlyLockDone = false;
        earlyItem.invalidateSizes();
        log("lock.armed early");
        display.setCurrent(earlyAlert, earlyForm);
        earlyTimer = new Timer();
        earlyTimer.schedule(new TimerTask() {
            public void run() {
                post(new Runnable() {
                    public void run() {
                        if (!earlyPainted) {
                            log("early.timeout");
                            finish();
                        }
                    }
                });
            }
        }, 5000);
    }

    /** The no-focus page proof, after the early first creation. */
    private void startPage() {
        if (earlyTimer != null) {
            earlyTimer.cancel();
            earlyTimer = null;
        }
        /*
         * A separate Form with a commandless CustomItem and plain Strings
         * has no focusable item. The next two stages therefore need the
         * real PAGE keys; the fixture never calls setCurrentItem here.
         */
        pageForm = new Form("Page");
        pageItem = new PageItem();
        pageForm.append(pageItem);
        for (int i = 0; i < 24; i++) {
            StringItem row = new StringItem(null, "page row " + i);

            /* Distinct rows force a page body taller than the screen. */
            row.setLayout(Item.LAYOUT_NEWLINE_AFTER);
            pageForm.append(row);
        }
        display.setCurrent(pageForm);
    }

    /** The main Form starts only after the page hide/show proof. */
    private void startMain() {
        if (mainStarted) {
            return;
        }
        mainStarted = true;
        custom = new Painted("Custom");
        custom.setPreferredSize(40, 20);
        run = new Command("Run", Command.ITEM, 1);
        custom.addCommand(run);
        custom.setItemCommandListener(this);

        other = new StringItem("Other", "neighbour");
        other.addCommand(new Command("Other", Command.ITEM, 1));
        other.setItemCommandListener(this);

        form = new ProbeForm("Native custom");
        form.append(custom);
        form.append(other);
        for (int i = 0; i < 20; i++) {
            StringItem row = new StringItem(null, "row " + i);

            /* Distinct rows keep Lower below the 268 px item viewport. */
            row.setLayout(Item.LAYOUT_NEWLINE_AFTER);
            form.append(row);
        }
        lower = new TextField("Lower", "", 16, TextField.ANY);
        form.append(lower);

        log("start");
        display.setCurrent(form);
        display.setCurrentItem(custom);
    }

    protected void pauseApp() {
    }

    protected void destroyApp(boolean unconditional) {
        stopTimer();
        stopRecovery();
        if (earlyTimer != null) {
            earlyTimer.cancel();
            earlyTimer = null;
        }
    }

    /** The runtime reported the content rectangle. */
    private void sized(int width, int height) {
        if (width <= 0 || height <= 0) {
            log("bad-size " + width + "x" + height);
        }
        log("size " + width + "x" + height);
        if (!sizeInvalidate && stage == AFTER_LOCKED) {
            sizeInvalidate = true;
            /* Called from the runtime's size callback, under its callout
               lock: the app-visible lock test for deferred invalidation. */
            custom.invalidateSizes();
            log("invalidate-returned");
        }
    }

    /** The runtime asked for content pixels at this granted size. */
    private void painted(Graphics g, int width, int height) {
        if (throwPaint) {
            throwPaint = false;
            log("paint.throw");
            throw new RuntimeException("probe paint failure");
        }
        checkGraphics(g, width, height);
        log("paint " + width + "x" + height);
        fillPattern(g, width, height);
        if (!firstPaint) {
            firstPaint = true;
            /*
             * The cache is valid after the post-show clamp; these public
             * readbacks expose the final initial lock and grant. The checker
             * owns the exact profile numbers (this fixture's inputs give the
             * single-line minimum total and a 1 px content height).
             */
            log("initial.min " + custom.getMinimumWidth() + "x"
                + custom.getMinimumHeight());
            log("initial.pref " + custom.getPreferredWidth() + "x"
                + custom.getPreferredHeight());
            log("initial.grant " + width + "x" + height);
            /* The next callback must start from a fresh origin again. */
            g.translate(1, 0);
            log("first.translate 1,0");
            stage = INSERT_REPAINT;
            post(new Runnable() {
                public void run() {
                    insertAndRepaint();
                }
            });
        } else if (stage == AFTER_INSERT) {
            stage = LOCK_PENDING;
            post(new Runnable() {
                public void run() {
                    lockSize();
                }
            });
        } else if (stage == AFTER_LOCKED) {
            if (width < 90 || height < 40) {
                /* A request queued before the locked layout; wait for it. */
                log("locked-stale " + width + "x" + height);
            } else if (width > 120 || height >= 80) {
                log("bad-locked " + width + "x" + height);
            } else {
                log("locked " + width + "x" + height);
                stage = RESIZE_80;
                post(new Runnable() {
                    public void run() {
                        resizeTo80();
                    }
                });
            }
        } else if (stage == RESIZE_80) {
            log("resize.paint " + width + "x" + height);
            if (width != lastPrefWidth || height != lastPrefHeight) {
                log("bad-resize " + lastPrefWidth + "x" + lastPrefHeight);
            } else {
                log("resize.ok");
            }
            custom.setPreferredSize(120, 80);
            log("resize.120");
            stage = RESIZE_120;
        } else if (stage == RESIZE_120) {
            log("resize.restored " + width + "x" + height);
            stage = AFTER_SCROLL;
            post(new Runnable() {
                public void run() {
                    scrollAwayFocused();
                }
            });
        } else if (stage == PAINT_MUTATE) {
            mutateInPaint();
        } else if (stage == MUTATE_WAIT) {
            stopTimer();
            log("mutate.paint");
            stage = MUTATE_DONE;
            post(new Runnable() {
                public void run() {
                    deleteAndAppend();
                }
            });
        } else if (stage == AFTER_SET_SHOW) {
            /*
             * Let the Form.set re-show reach a real stable paint before the
             * deleteAll entry; the guard prevents a duplicate post.
             */
            stopTimer();
            stage = AFTER_SET_PAINT;
            post(new Runnable() {
                public void run() {
                    beginDeleteAll();
                }
            });
        } else if (stage == THROW_WAIT) {
            stopTimer();
            stopRecovery();
            log("paint.recovered");
            stage = THROW_DONE;
            post(new Runnable() {
                public void run() {
                    showAlert();
                }
            });
        } else if (stage == ALERT_WAIT) {
            if (display.getCurrent() != alert) {
                /*
                 * A repaint that arrives after the Alert left is the
                 * foreground form painting, not the background request.
                 */
                log("alert.foreground-paint " + width + "x" + height);
            } else {
                final int alertWidth = width;
                final int alertHeight = height;

                stopTimer();
                log("alert.paint " + alertWidth + "x" + alertHeight);
                stage = ALERT_PUBLISHED;
                /*
                 * The image is published when this paint returns. Observe
                 * that publication with the Alert still current; the caller
                 * captures the frame after this marker if it wants pixels.
                 */
                post(new Runnable() {
                    public void run() {
                        if (display.getCurrent() == alert) {
                            log("alert.published " + alertWidth + "x"
                                + alertHeight);
                        } else {
                            log("alert.published-after-return " + alertWidth
                                + "x" + alertHeight);
                        }
                        stage = ALERT_RETURN_WAIT;
                        startTimer(15000);
                    }
                });
            }
        } else if (stage == ALERT_RETURN_WAIT
                   && display.getCurrent() == form) {
            /* The Alert timed out and the return Form is really shown. */
            stopTimer();
            log("alert.returned");
            stage = ALERT_DONE;
            /* The stable capture stage keeps the 120x80 lock. */
            custom.setPreferredSize(120, 80);
            post(new Runnable() {
                public void run() {
                    leaveStage();
                }
            });
        } else if (stage == READY_WAIT) {
            final int readyWidth = width;
            final int readyHeight = height;

            stage = READY_FENCE;
            /* This runs after the paint returns and the pixels are shown. */
            post(new Runnable() {
                public void run() {
                    log("frame.ready " + readyWidth + "x" + readyHeight);
                    log("ready command");
                    stage = COMMAND;
                }
            });
        }
    }

    private void insertAndRepaint() {
        log("insert+repaint");
        form.insert(0, new StringItem(null, "before custom"));
        custom.refresh();
        stage = AFTER_INSERT;
    }

    private void lockSize() {
        log("locked-size");
        custom.setPreferredSize(120, 80);
        stage = AFTER_LOCKED;
    }

    private void resizeTo80() {
        log("resize.80");
        custom.setPreferredSize(80, -1);
    }

    private void throwStage() {
        log("throw.armed");
        throwPaint = true;
        stage = THROW_WAIT;
        startTimer(10000);
        custom.refresh();
        recoveryTimer = new Timer();
        recoveryTimer.schedule(new TimerTask() {
            public void run() {
                post(new Runnable() {
                    public void run() {
                        log("throw.recover");
                        if (stage == THROW_WAIT) {
                            custom.refresh();
                        }
                    }
                });
            }
        }, 1000);
    }

    private void stopRecovery() {
        if (recoveryTimer != null) {
            recoveryTimer.cancel();
            recoveryTimer = null;
        }
    }

    private void leaveStage() {
        log("leave.armed");
        stage = LEAVE_WAIT;
        Form leave = new Form("Leave");
        for (int i = 0; i < 8; i++) {
            leave.append(new StringItem(null, "leave row " + i));
        }
        display.setCurrent(leave);
        startTimer(60000);
    }

    private void mutateInPaint() {
        log("paint-mutate start");
        int at = indexOf(custom);
        if (at < 0) {
            log("bad-index");
            return;
        }
        form.delete(at);
        form.insert(at, custom);
        log("paint-mutate done");
        /*
         * Deleting the focused item leaves focus on Lower below the fold;
         * restore the same CustomItem only after this paint callback returns.
         * The wait stage and its timer exist before the serialized restore.
         */
        stage = MUTATE_WAIT;
        startTimer(30000);
        post(new Runnable() {
            public void run() {
                display.setCurrentItem(custom);
            }
        });
    }

    private void scrollAwayFocused() {
        log("scroll-away");
        stage = SCROLL_AWAY;
        display.setCurrentItem(lower);
        startTimer(60000);
    }

    private void deleteAndAppend() {
        log("lifecycle delete+append");
        int at = indexOf(custom);
        if (at < 0) {
            log("bad-index");
            return;
        }
        form.delete(at);
        form.insert(at, custom);
        display.setCurrentItem(custom);
        stage = DELETE_APPEND;
    }

    private int indexOf(Item item) {
        for (int i = 0; i < form.size(); i++) {
            if (form.get(i) == item) {
                return i;
            }
        }
        return -1;
    }

    private void formSet() {
        log("lifecycle set");
        int at = indexOf(custom);
        if (at < 0) {
            log("bad-index");
            return;
        }
        /* Form.set rejects an item that still has an owner. */
        form.delete(at);
        form.set(0, custom);
        display.setCurrentItem(custom);
        stage = FORM_SET;
    }

    private void beginDeleteAll() {
        log("lifecycle deleteAll+append");
        /*
         * DELETE_ALL is set before deleteAll so the following real hide is
         * classified, and a bounded timer covers a missing show.
         */
        stage = DELETE_ALL;
        startTimer(30000);
        form.deleteAll();
    }

    private void appendAfterDeleteAll() {
        /* deleteAll released both owners; reappend the same two objects. */
        form.append(other);
        form.append(custom);
        display.setCurrentItem(custom);
    }

    private void showAlert() {
        log("alert.start");
        alert = new Alert("Background", "paint pending",
                          null, AlertType.INFO);
        alert.setTimeout(1500);
        stage = ALERT_WAIT;
        display.setCurrent(alert);
        /*
         * The tall row sticks out of the alert's opaque box, so its visible
         * part really paints while Display.getCurrent() is the Alert.
         */
        custom.setPreferredSize(120, 200);
        custom.refresh();
        log("alert.repaint-returned");
        startTimer(10000);
    }

    private void waitForCommand() {
        display.setCurrentItem(custom);
        /* The fence runs after the frame with the 120x80 lock is shown. */
        stage = READY_WAIT;
        custom.refresh();
        startTimer(60000);
    }

    private void startTimer(long millis) {
        stopTimer();
        timer = new Timer();
        timer.schedule(new TimerTask() {
            public void run() {
                timeout();
            }
        }, millis);
    }

    private void timeout() {
        post(new Runnable() {
            public void run() {
                log("timeout " + stage);
                finish();
            }
        });
    }

    private void finish() {
        stopTimer();
        stopRecovery();
        if (earlyTimer != null) {
            earlyTimer.cancel();
            earlyTimer = null;
        }
        stage = DONE;
        log("done");
        notifyDestroyed();
    }

    private void stopTimer() {
        if (timer != null) {
            timer.cancel();
            timer = null;
        }
    }

    private void post(Runnable task) {
        display.callSerially(task);
    }

    private static void fillPattern(Graphics g, int width, int height) {
        int half = width / 2;

        g.setColor(255, 0, 0);
        g.fillRect(0, 0, half, height);
        g.setColor(0, 255, 0);
        g.fillRect(half, 0, width - half, height);
        /* The visible right and bottom edges are the clipping sentinel. */
        g.setColor(0, 0, 255);
        g.fillRect(width - 1, 0, 1, height);
        g.fillRect(0, height - 1, width, 1);
        g.setColor(0);
    }

    private static void checkGraphics(Graphics g, int width, int height) {
        if (g.getTranslateX() != 0 || g.getTranslateY() != 0) {
            log("bad-origin " + g.getTranslateX() + "," + g.getTranslateY());
        }
        if (g.getColor() != 0) {
            log("bad-color " + g.getColor());
        }
        if (g.getFont() != Font.getDefaultFont()) {
            log("bad-font");
        }
        if (g.getStrokeStyle() != Graphics.SOLID) {
            log("bad-stroke");
        }
        if (g.getClipX() != 0 || g.getClipY() != 0 ||
                g.getClipWidth() != width || g.getClipHeight() != height) {
            log("bad-clip " + g.getClipX() + "," + g.getClipY() + " " +
                g.getClipWidth() + "x" + g.getClipHeight());
        }
    }

    /**
     * Proves the current size callback does not hold LCDUILock: a helper
     * thread calls setLabel(getLabel()), which takes LCDUILock and is an
     * equal-label no-op. CLDC has no timed Thread.join(), so the helper
     * signals a monitor and the callback waits with a bounded
     * Object.wait(remaining).
     */
    private void probeItemLock(final CustomItem item, String where) {
        final Object monitor = new Object();
        final boolean[] done = new boolean[1];
        final boolean[] locked = new boolean[1];
        Thread helper = new Thread(new Runnable() {
            public void run() {
                String value = item.getLabel();
                item.setLabel(value);
                synchronized (monitor) {
                    locked[0] = true;
                    done[0] = true;
                    monitor.notifyAll();
                }
            }
        });

        long deadline = System.currentTimeMillis() + 2000;
        helper.start();
        synchronized (monitor) {
            while (!done[0]) {
                long remaining = deadline - System.currentTimeMillis();
                if (remaining <= 0) {
                    break;
                }
                try {
                    monitor.wait(remaining);
                } catch (InterruptedException e) {
                    break;
                }
            }
        }
        if (done[0] && locked[0]) {
            log("lock.ok " + where);
        } else {
            log("bad-lock " + where);
        }
    }

    private static void log(String line) {
        System.out.println("PM-NATIVE-CUSTOM " + line);
    }

    /* ---- CustomItem callbacks ---------------------------------------- */

    void shown() {
        log("show");
        if (stage == MUTATE_WAIT) {
            log("mutate.show");
        } else if (stage == SCROLL_BACK) {
            /*
             * The immediate paint after this show must not mutate; arm the
             * staged paint from the next serialized slice, before refresh.
             */
            post(new Runnable() {
                public void run() {
                    log("paint-mutate.armed");
                    stage = PAINT_MUTATE;
                    custom.refresh();
                }
            });
        } else if (stage == AFTER_DELETE_HIDE) {
            log("lifecycle.show");
            stage = AFTER_DELETE_SHOW;
            post(new Runnable() {
                public void run() {
                    formSet();
                }
            });
        } else if (stage == AFTER_SET_HIDE) {
            log("set.show");
            stage = AFTER_SET_SHOW;
            /* Bound the wait for the real paint that arms deleteAll. */
            startTimer(30000);
        } else if (stage == AFTER_ALL_HIDE) {
            log("deleteAll.show");
            stage = AFTER_ALL_SHOW;
            post(new Runnable() {
                public void run() {
                    throwStage();
                }
            });
        } else if (stage == LEAVE_BACK) {
            log("leave.show");
            stage = LEAVE_DONE;
            post(new Runnable() {
                public void run() {
                    waitForCommand();
                }
            });
        } else if (stage == ALERT_WAIT) {
            log("alert.show");
        }
    }

    void hidden() {
        log("hide");
        if (stage == MUTATE_WAIT) {
            log("mutate.hide");
        } else if (stage == SCROLL_AWAY) {
            stopTimer();
            stage = SCROLL_BACK;
            log("scroll-back");
            post(new Runnable() {
                public void run() {
                    display.setCurrentItem(custom);
                }
            });
        } else if (stage == DELETE_APPEND) {
            log("lifecycle.hide");
            stage = AFTER_DELETE_HIDE;
        } else if (stage == FORM_SET) {
            log("set.hide");
            stage = AFTER_SET_HIDE;
        } else if (stage == DELETE_ALL) {
            log("deleteAll.hide");
            stage = AFTER_ALL_HIDE;
            /* Reappend only after this real hide callback returns. */
            post(new Runnable() {
                public void run() {
                    appendAfterDeleteAll();
                }
            });
        } else if (stage == LEAVE_WAIT) {
            stopTimer();
            log("leave.hide");
            stage = LEAVE_BACK;
            post(new Runnable() {
                public void run() {
                    display.setCurrent(form);
                    display.setCurrentItem(custom);
                }
            });
        } else if (stage == ALERT_WAIT) {
            log("alert.hide");
        }
    }

    public void commandAction(Command command, Item item) {
        if (stage != COMMAND || commandSeen) {
            log("bad-command-stage " + stage);
            return;
        }
        commandSeen = true;
        if (item == custom && command == run) {
            log("command target");
        } else {
            log("bad-command-item");
        }
        post(new Runnable() {
            public void run() {
                finish();
            }
        });
    }

    /** Arms the normal-show lock probe at the real show boundary. */
    private final class ProbeForm extends Form {

        ProbeForm(String title) {
            super(title);
        }

        protected void sizeChanged(int width, int height) {
            super.sizeChanged(width, height);
            if (!mainLockArmed && mainLockDone) {
                mainLockArmed = true;
                mainLockDone = false;
                log("lock.armed main");
                custom.invalidateSizes();
            }
        }
    }

    private final class EarlyItem extends CustomItem {

        EarlyItem() {
            super("Early");
        }

        /* The probe invalidates only at the explicit show arm. */
        void invalidateSizes() {
            invalidate();
        }

        protected int getMinContentWidth() {
            return 16;
        }

        protected int getMinContentHeight() {
            return 8;
        }

        protected int getPrefContentWidth(int height) {
            return 32;
        }

        protected int getPrefContentHeight(int width) {
            if (earlyLockArmed && !earlyLockDone) {
                earlyLockDone = true;
                probeItemLock(this, "early");
            }
            return 12;
        }

        protected void paint(Graphics g, int width, int height) {
            checkGraphics(g, width, height);
            g.setColor(255, 0, 0);
            g.fillRect(0, 0, width, height);
            g.setColor(0);
            log("early.paint");
            if (!earlyPainted) {
                earlyPainted = true;
                post(new Runnable() {
                    public void run() {
                        startPage();
                    }
                });
            }
        }

        protected void showNotify() {
            log("early.show");
        }

        protected void hideNotify() {
            log("early.hide");
        }
    }

    private final class PageItem extends CustomItem {

        PageItem() {
            super("Page");
        }

        protected int getMinContentWidth() {
            return 16;
        }

        protected int getMinContentHeight() {
            return 8;
        }

        protected int getPrefContentWidth(int height) {
            return 32;
        }

        protected int getPrefContentHeight(int width) {
            return 8;
        }

        protected void paint(Graphics g, int width, int height) {
            checkGraphics(g, width, height);
            g.setColor(255, 0, 0);
            g.fillRect(0, 0, width, height);
            g.setColor(0);
        }

        protected void showNotify() {
            if (!pageInitial) {
                pageInitial = true;
                log("page.initial");
                startTimer(60000);
                post(new Runnable() {
                    public void run() {
                        log("ready page-down");
                    }
                });
            } else if (!pageDone) {
                pageDone = true;
                stopTimer();
                log("page.show");
                post(new Runnable() {
                    public void run() {
                        startMain();
                    }
                });
            }
        }

        protected void hideNotify() {
            if (!pageInitial || pageHidden || pageDone) {
                return;
            }
            pageHidden = true;
            stopTimer();
            log("page.hide");
            startTimer(60000);
            post(new Runnable() {
                public void run() {
                    log("ready page-up");
                }
            });
        }
    }

    private static final class Measure extends CustomItem {

        Measure() {
            super("");
        }

        protected int getMinContentWidth() {
            return 16;
        }

        protected int getMinContentHeight() {
            return 8;
        }

        protected int getPrefContentWidth(int height) {
            return 32;
        }

        protected int getPrefContentHeight(int width) {
            return 8;
        }

        protected void paint(Graphics g, int width, int height) {
        }
    }

    private final class Painted extends CustomItem {

        Painted(String label) {
            super(label);
        }

        /* CustomItem.repaint() is protected; expose a probe-internal call. */
        void refresh() {
            repaint();
        }

        /* The size-invalidate lock test needs the real invalidate(). */
        void invalidateSizes() {
            invalidate();
        }

        protected int getPrefContentHeight(int width) {
            if (mainLockArmed && !mainLockDone) {
                mainLockDone = true;
                probeItemLock(this, "main");
            }
            lastPrefWidth = width;
            lastPrefHeight = width < 0 ? 20 : 10 + width / 10 + width % 7;
            return lastPrefHeight;
        }

        protected int getMinContentWidth() {
            return 1;
        }

        protected int getMinContentHeight() {
            return 1;
        }

        protected int getPrefContentWidth(int height) {
            return 40;
        }

        protected void paint(Graphics g, int width, int height) {
            painted(g, width, height);
        }

        protected void sizeChanged(int width, int height) {
            sized(width, height);
        }

        protected void showNotify() {
            shown();
        }

        protected void hideNotify() {
            hidden();
        }
    }
}
