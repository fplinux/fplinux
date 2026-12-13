// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.loader;

import java.io.IOException;
import javax.microedition.m3g.Group;
import javax.microedition.m3g.Image2D;
import javax.microedition.m3g.Loader;
import javax.microedition.m3g.Object3D;
import javax.microedition.m3g.Sprite3D;
import javax.microedition.midlet.MIDlet;

public class M3gLoaderMIDlet extends MIDlet {
    private int failures;
    private String base;

    private void check(String scenario, boolean passed) {
        if (!passed) {
            failures++;
            System.out.println("PM-M3G-LOADER " + scenario + " wrong");
        }
    }

    private static Group singleGroup(Object3D[] roots) {
        return roots.length == 1 && roots[0] instanceof Group ? (Group) roots[0] : null;
    }

    private Group loadGroup(String name) throws IOException {
        Group group = singleGroup(Loader.load(name));
        if (group == null) check("group root " + name, false);
        return group;
    }

    private Image2D loadImage(String name) throws IOException {
        Object3D[] roots = Loader.load(name);
        if (roots.length != 1 || !(roots[0] instanceof Image2D)) {
            check("image root " + name, false);
            return null;
        }
        return (Image2D) roots[0];
    }

    private void expectFailure(String name, String message) {
        try {
            Loader.load(name);
            check("load " + name, false);
        } catch (IOException expected) {
            check("load " + name, message.equals(expected.getMessage()));
        }
    }

    private void expectFailure(byte[] data, String scenario, String message) {
        try {
            Loader.load(data, 0);
            check(scenario, false);
        } catch (IOException expected) {
            check(scenario, message.equals(expected.getMessage()));
        }
    }

    private void classpath() throws IOException {
        Group scene = loadGroup("/assets/scene.m3g");
        check("classpath root id", scene != null && scene.getUserID() == 1);
        check("classpath relative child", scene != null && scene.find(44) instanceof Group);
        Object3D sprite = scene == null ? null : scene.find(55);
        check("classpath relative image", sprite instanceof Sprite3D &&
              ((Sprite3D) sprite).getImage().getFormat() == Image2D.RGB);

        Group relative = loadGroup("assets/scene.m3g");
        check("relative top-level name", relative != null && relative.getUserID() == 1);

        Group refsOnly = loadGroup("/assets/refs-only.m3g");
        check("classpath refs-only", refsOnly != null && refsOnly.getUserID() == 44);

        Group absolute = loadGroup("/assets/absolute.m3g");
        check("classpath absolute path reference", absolute != null &&
              absolute.getUserID() == 44);

        Group compressed = loadGroup("/assets/compressed.m3g");
        check("classpath compressed external section", compressed != null &&
              compressed.getUserID() == 44);

        Image2D escaped = loadImage("/assets/escaped.m3g");
        check("classpath percent-decoded reference", escaped != null &&
              escaped.getFormat() == Image2D.RGB);
        Image2D literal = loadImage("/assets/blue car.png");
        check("classpath literal direct name", literal != null &&
              literal.getFormat() == Image2D.RGB);

        expectFailure("/assets/blue%20car.png",
                      "missing M3G resource /assets/blue%20car.png");
        expectFailure("/assets/fragment.m3g", "cyclic M3G resource");
        expectFailure("/Assets/scene.m3g", "missing M3G resource /Assets/scene.m3g");
        expectFailure("file://localhost/", "M3G transport file://localhost/");
        expectFailure("/cycle/a.m3g", "cyclic M3G resource");
        expectFailure("/bad/placement.m3g", "M3G external reference section");
        expectFailure("/bad/flag.m3g", "M3G external reference flag");
        expectFailure("/bad/mixed.m3g", "M3G external reference section");
    }

    private void byteArray() throws IOException {
        Group child = singleGroup(Loader.load(
            M3gLoaderFiles.externalReference(base + "/assets/child.m3g"), 0));
        check("byte absolute M3G", child != null && child.getUserID() == 44);

        Object3D[] image = Loader.load(
            M3gLoaderFiles.externalReference(base + "/shared/tex"), 0);
        check("byte absolute PNG", image.length == 1 && image[0] instanceof Image2D &&
              ((Image2D) image[0]).getFormat() == Image2D.RGB);

        expectFailure(M3gLoaderFiles.externalReference("child.m3g"),
                      "byte relative reference", "relative M3G external reference");
        expectFailure(M3gLoaderFiles.externalReference("/pics/texture.png"),
                      "byte root-relative reference", "relative M3G external reference");
    }

    private void http() throws IOException {
        if (base == null) {
            check("test port", false);
            return;
        }
        Group scene = singleGroup(Loader.load(base + "/assets/scene.m3g"));
        check("http root id", scene != null && scene.getUserID() == 1);
        check("http relative child", scene != null && scene.find(44) instanceof Group);
        Object3D sprite = scene == null ? null : scene.find(55);
        check("http relative normalized image", sprite instanceof Sprite3D &&
              ((Sprite3D) sprite).getImage().getFormat() == Image2D.RGB);

        Group refsOnly = singleGroup(Loader.load(base + "/assets/refs-only.m3g"));
        check("http refs-only", refsOnly != null && refsOnly.getUserID() == 44);

        Group absolute = singleGroup(Loader.load(base + "/assets/absolute.m3g"));
        check("http same-origin absolute path", absolute != null &&
              absolute.getUserID() == 44);

        Group compressed = singleGroup(Loader.load(base + "/assets/compressed.m3g"));
        check("http compressed external section", compressed != null &&
              compressed.getUserID() == 44);

        Group multi = singleGroup(Loader.load(base + "/assets/refs-multi.m3g"));
        check("http first external root", multi != null && multi.getUserID() == 1);

        Group query = singleGroup(Loader.load(base + "/query/scene.m3g"));
        check("http query preserved", query != null && query.getUserID() == 44);

        Group emptyQuery = singleGroup(Loader.load(base + "/query/target?variant=scene"));
        check("http empty query clears base", emptyQuery != null &&
              emptyQuery.getUserID() == 44);

        Group status203 = singleGroup(Loader.load(base + "/status/203"));
        check("http non-authoritative representation", status203 != null &&
              status203.getUserID() == 44);

        expectFailure(base + "/query/target", "M3G HTTP status 404");
        expectFailure(base + "/cycle/a.m3g", "cyclic M3G resource");
        expectFailure(base + "/missing.m3g", "M3G HTTP status 404");
        expectFailure(base + "/mime/text", "unsupported M3G content type text/plain");

        Group octet = singleGroup(Loader.load(base + "/mime/octet"));
        check("http octet-stream signature", octet != null && octet.getUserID() == 44);
    }

    protected void startApp() {
        base = getAppProperty("Test-Port");
        if (base != null) base = "http://127.0.0.1:" + base;
        try {
            classpath();
            if (base == null) {
                check("test port", false);
            } else {
                byteArray();
                http();
            }
        } catch (Throwable error) {
            failures++;
            System.out.println("PM-M3G-LOADER failure: " + error);
            error.printStackTrace();
        }
        System.out.println("PM-M3G-LOADER failures=" + failures);
        notifyDestroyed();
    }

    protected void pauseApp() {}

    protected void destroyApp(boolean unconditional) {}
}
