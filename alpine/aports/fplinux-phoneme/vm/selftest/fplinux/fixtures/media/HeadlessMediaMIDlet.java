/* SPDX-License-Identifier: GPL-2.0-only */
package fplinux.fixtures.media;

import com.nokia.mid.sound.Sound;
import java.io.ByteArrayInputStream;
import javax.microedition.media.Manager;
import javax.microedition.media.MediaException;
import javax.microedition.media.Player;
import javax.microedition.media.PlayerListener;
import javax.microedition.media.TimeBase;
import javax.microedition.midlet.MIDlet;

/** Exercises the native media bridge without a UI audio provider. */
public final class HeadlessMediaMIDlet extends MIDlet implements PlayerListener {
    private Player closedPlayer;
    private String closeEvent;
    private Object closeData;

    protected void startApp() {
        Player player = null;
        try {
            player = Manager.createPlayer(new ByteArrayInputStream(AudioMIDlet.wave()),
                                          "audio/x-wav");
            try {
                player.prefetch();
                throw new RuntimeException("Headless audio accepted");
            } catch (MediaException expected) {
                AudioMIDlet.require(player.getState() == Player.UNREALIZED,
                                    "False headless PREFETCHED");
            }
            try {
                Manager.playTone(69, 100, 50);
                throw new RuntimeException("Headless tone accepted");
            } catch (MediaException expected) {
            }
            nokiaSound();
            nokiaOtaCompatibility();
            timeBase();
            closeBeforePreparation();
            System.out.println("PM-MEDIA headless failure honest");
        } catch (Throwable failure) {
            System.out.println("PM-MEDIA FAIL " + failure);
            failure.printStackTrace();
        } finally {
            if (player != null) {
                player.close();
            }
            notifyDestroyed();
        }
    }

    private void timeBase() throws Exception {
        Player player = Manager.createPlayer(Manager.TONE_DEVICE_LOCATOR);
        try {
            try {
                player.getTimeBase();
                throw new RuntimeException("Unrealized time base accepted");
            } catch (IllegalStateException expected) {
            }
            player.realize();
            TimeBase timeBase = Manager.getSystemTimeBase();
            AudioMIDlet.require(player.getTimeBase() == timeBase, "Player time base differs");
            player.setTimeBase(null);
            long before = timeBase.getTime();
            Thread.sleep(30);
            AudioMIDlet.require(timeBase.getTime() > before, "System time base stopped");
        } finally {
            player.close();
        }
    }

    private void closeBeforePreparation() throws Exception {
        Player unopened = Manager.createPlayer(
            new ByteArrayInputStream(AudioMIDlet.wave()), "audio/x-wav");
        unopened.addPlayerListener(this);
        unopened.close();
        synchronized (this) {
            long deadline = System.currentTimeMillis() + 5000;
            long remaining;
            while (closedPlayer == null &&
                   (remaining = deadline - System.currentTimeMillis()) > 0) {
                wait(remaining);
            }
            AudioMIDlet.require(closedPlayer == unopened &&
                                PlayerListener.CLOSED.equals(closeEvent) &&
                                closeData == null,
                                "Close event for an unrealized player");
        }
    }

    public synchronized void playerUpdate(Player player, String event, Object data) {
        closedPlayer = player;
        closeEvent = event;
        closeData = data;
        notifyAll();
    }

    private void nokiaSound() {
        // Untitled program: scale 1, tempo 160, one quarter-note A.
        byte[] ota = { 2, 74, 58, 64, 4, 0, 6, (byte) 137, 3, 72, 0 };
        Sound sound = new Sound(ota, Sound.FORMAT_TONE);
        AudioMIDlet.require(sound.getState() == Sound.SOUND_STOPPED,
                            "OTA sound was not initialized");
        sound.play(1);
        AudioMIDlet.require(sound.getState() == Sound.SOUND_STOPPED,
                            "Headless Nokia sound reports playback");
        sound.init(1000, 500L);
        AudioMIDlet.require(sound.getState() == Sound.SOUND_STOPPED,
                            "Simple sound was not initialized");
        sound.setGain(-1);
        AudioMIDlet.require(sound.getGain() == 0, "Nokia gain floor");
        sound.setGain(256);
        AudioMIDlet.require(sound.getGain() == 255, "Nokia gain ceiling");
        rejectOtaTone(sound, new byte[] { 2, 74, 58 }, "Incomplete OTA header accepted");
    }

    private static void nokiaOtaCompatibility() {
        // Staccato, reserved style, quarter-note A-sharp, reserved instruction.
        byte[] playable = { 2, 74, 58, -128, 64, 0, -114, 121, -76, 112 };
        Sound sound = new Sound(playable, Sound.FORMAT_TONE);
        AudioMIDlet.require(sound.getState() == Sound.SOUND_STOPPED,
                            "OTA note before a reserved instruction was lost");

        // A complete note followed by a second note with an incomplete payload.
        rejectOtaTone(sound, new byte[] { 2, 74, 58, -128, 64, 0, 70, -48, 64 },
                      "Truncated OTA note accepted");
        // A pattern with only a reserved instruction.
        rejectOtaTone(sound, new byte[] { 2, 74, 58, -128, 64, 0, 60 },
                      "Reserved OTA instruction accepted without a note");
        // The first of two patterns contains a note then a reserved instruction.
        rejectOtaTone(sound, new byte[] { 2, 74, 58, -128, -128, 0, 70, -47, -62, 0, 38, -48 },
                      "Reserved OTA instruction accepted before a later pattern");
        // A repeating pattern contains a note then a reserved instruction.
        rejectOtaTone(sound, new byte[] { 2, 74, 58, -128, 64, 32, 70, -47, -64 },
                      "Reserved OTA instruction accepted in a repeating pattern");
    }

    private static void rejectOtaTone(Sound sound, byte[] data, String failure) {
        try {
            sound.init(data, Sound.FORMAT_TONE);
            throw new RuntimeException(failure);
        } catch (IllegalArgumentException expected) {
            AudioMIDlet.require(sound.getState() == Sound.SOUND_UNINITIALIZED,
                                "Failed Nokia sound init kept old sound");
        }
    }

    protected void pauseApp() {
    }

    protected void destroyApp(boolean unconditional) {
    }
}
