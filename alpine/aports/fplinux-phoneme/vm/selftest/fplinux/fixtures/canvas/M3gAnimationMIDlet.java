// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.canvas;

import com.nokia.mid.ui.DirectUtils;
import java.io.IOException;
import java.util.Hashtable;
import javax.microedition.lcdui.Graphics;
import javax.microedition.lcdui.Image;
import javax.microedition.m3g.AnimationController;
import javax.microedition.m3g.AnimationTrack;
import javax.microedition.m3g.Appearance;
import javax.microedition.m3g.Background;
import javax.microedition.m3g.Camera;
import javax.microedition.m3g.Fog;
import javax.microedition.m3g.Graphics3D;
import javax.microedition.m3g.Group;
import javax.microedition.m3g.Image2D;
import javax.microedition.m3g.KeyframeSequence;
import javax.microedition.m3g.Light;
import javax.microedition.m3g.Loader;
import javax.microedition.m3g.Material;
import javax.microedition.m3g.Mesh;
import javax.microedition.m3g.MorphingMesh;
import javax.microedition.m3g.Object3D;
import javax.microedition.m3g.SkinnedMesh;
import javax.microedition.m3g.Sprite3D;
import javax.microedition.m3g.Texture2D;
import javax.microedition.m3g.Transform;
import javax.microedition.m3g.TriangleStripArray;
import javax.microedition.m3g.VertexArray;
import javax.microedition.m3g.VertexBuffer;
import javax.microedition.midlet.MIDlet;

public class M3gAnimationMIDlet extends MIDlet {
    private static final float[] RED = { 1, 0, 0 };

    // M3G 1.0 scene with a 2x1 RGB image, appearance, and cropped Sprite3D
    // carrying two user parameters.
    private static final byte[] SPRITE_SCENE = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, -9, 0, 0,
        0, -9, 0, 0, 0, 0, 43, 2, -69, 18, 0, -51, 0, 0, 0, -64,
        0, 0, 0, 10, 36, 0, 0, 0, 6, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 99, 0, 2, 0, 0, 0, 1, 0, 0, 0, 0, 0,
        0, 0, 6, 0, 0, 0, -1, 0, 0, 0, -1, 0, 3, 33, 0, 0,
        0, 9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 18, 108, 0, 0, 0, 42, 0, 0, 0, 0, 0, 0, 0,
        2, 0, 0, 0,
        7, 0, 0, 0, 3, 0, 0, 0, '3', '2', '0',
        -87, -53, -19, -113, 2, 0, 0, 0, 0, -2,
        1, 0, 0, 64, 64, 0, 0, 0, -64, 0, 0, -128, 64,
        0, 0, 0, 64, 0, 0, -128, 63, 0, 0, -128, 63, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -128, 63, 0, 1, 0, -128,
        7, 0, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0, 1, 1, 0,
        0, 0, 0, 0, 0, 0, -1, -1, -1, -1, 1, 0, 0, 0, -100, 18,
        88, -33,
    };

    private int failures;

    private void check(String scenario, boolean passed) {
        if (!passed) {
            failures++;
            System.out.println("PM-M3G-ANIMATION " + scenario + " wrong");
        }
    }

    private static AnimationTrack track(int property, float[] value, float weight) {
        KeyframeSequence sequence = new KeyframeSequence(1, value.length, KeyframeSequence.STEP);
        sequence.setKeyframe(0, 0, value);
        AnimationController controller = new AnimationController();
        controller.setWeight(weight);
        AnimationTrack track = new AnimationTrack(sequence, property);
        track.setController(controller);
        return track;
    }

    private static void add(Object3D object, int property, float[] value) {
        object.addAnimationTrack(track(property, value, 1));
    }

    private void propertyValues() {
        Material material = new Material();
        add(material, AnimationTrack.DIFFUSE_COLOR, RED);
        add(material, AnimationTrack.ALPHA, new float[] { .5f });
        add(material, AnimationTrack.AMBIENT_COLOR, new float[] { 0, 1, 0 });
        add(material, AnimationTrack.EMISSIVE_COLOR, new float[] { 0, 0, 1 });
        add(material, AnimationTrack.SPECULAR_COLOR, RED);
        add(material, AnimationTrack.SHININESS, new float[] { 200 });
        material.animate(0);
        check("material properties", material.getColor(Material.DIFFUSE) == 0x80ff0000 &&
              material.getColor(Material.AMBIENT) == 0x00ff00 &&
              material.getColor(Material.EMISSIVE) == 0x0000ff &&
              material.getColor(Material.SPECULAR) == 0xff0000 &&
              material.getShininess() == 128);

        Background background = new Background();
        add(background, AnimationTrack.COLOR, RED);
        add(background, AnimationTrack.ALPHA, new float[] { .5f });
        add(background, AnimationTrack.CROP, new float[] { 3, 4, 5, 6 });
        background.animate(0);
        check("background properties", background.getColor() == 0x80ff0000 &&
              background.getCropX() == 3 && background.getCropY() == 4 &&
              background.getCropWidth() == 5 && background.getCropHeight() == 6);

        Fog fog = new Fog();
        add(fog, AnimationTrack.COLOR, RED);
        add(fog, AnimationTrack.DENSITY, new float[] { .25f });
        add(fog, AnimationTrack.NEAR_DISTANCE, new float[] { 2 });
        add(fog, AnimationTrack.FAR_DISTANCE, new float[] { 9 });
        fog.animate(0);
        check("fog properties", fog.getColor() == 0xff0000 && fog.getDensity() == .25f &&
              fog.getNearDistance() == 2 && fog.getFarDistance() == 9);

        Light light = new Light();
        add(light, AnimationTrack.COLOR, RED);
        add(light, AnimationTrack.INTENSITY, new float[] { -.25f });
        add(light, AnimationTrack.SPOT_ANGLE, new float[] { 30 });
        add(light, AnimationTrack.SPOT_EXPONENT, new float[] { 7 });
        light.animate(0);
        check("light properties", light.getColor() == 0xff0000 &&
              light.getIntensity() == -.25f && light.getSpotAngle() == 30 &&
              light.getSpotExponent() == 7);

        VertexBuffer vertices = new VertexBuffer();
        add(vertices, AnimationTrack.COLOR, RED);
        add(vertices, AnimationTrack.ALPHA, new float[] { 0 });
        vertices.animate(0);
        check("vertex color and alpha", vertices.getDefaultColor() == 0x00ff0000);

        Texture2D texture = new Texture2D(new Image2D(Image2D.RGB, 2, 2));
        add(texture, AnimationTrack.COLOR, RED);
        texture.animate(0);
        check("texture blend color", texture.getBlendColor() == 0xff0000);
    }

    private void weightedTracks() {
        Group group = new Group();
        group.addAnimationTrack(track(AnimationTrack.TRANSLATION, new float[] { 4, 0, 0 }, .25f));
        group.addAnimationTrack(track(AnimationTrack.TRANSLATION, new float[] { 8, 0, 0 }, .75f));
        group.addAnimationTrack(track(AnimationTrack.TRANSLATION, new float[] { 100, 0, 0 }, 0));
        group.animate(0);
        float[] translation = new float[3];
        group.getTranslation(translation);
        check("active controller weights", translation[0] == 7 && translation[1] == 0 &&
              translation[2] == 0);
    }

    private void trackAttachment() {
        Group group = new Group();
        AnimationTrack uniform = track(AnimationTrack.SCALE, new float[] { 2 }, 1);
        group.addAnimationTrack(uniform);
        try {
            group.addAnimationTrack(uniform);
            check("duplicate track rejection", false);
        } catch (IllegalArgumentException expected) {
        }
        try {
            add(group, AnimationTrack.SCALE, new float[] { 1, 2, 3 });
            check("mixed keyframe sizes rejection", false);
        } catch (IllegalArgumentException expected) {
        }
        try {
            add(new Material(), AnimationTrack.TRANSLATION, RED);
            check("incompatible property rejection", false);
        } catch (IllegalArgumentException expected) {
        }
        try {
            track(AnimationTrack.ALPHA, new float[] { .5f, 1 }, 1);
            check("incompatible sequence size rejection", false);
        } catch (IllegalArgumentException expected) {
        }
        group.animate(0);
        float[] scale = new float[3];
        group.getScale(scale);
        check("uniform scale track remains", group.getAnimationTrackCount() == 1 &&
              scale[0] == 2 && scale[1] == 2 && scale[2] == 2);
    }

    private void cameraAnimation() {
        Camera camera = new Camera();
        AnimationTrack field = track(AnimationTrack.FIELD_OF_VIEW, new float[] { 200 }, 1);
        camera.addAnimationTrack(field);
        add(camera, AnimationTrack.NEAR_DISTANCE, new float[] { -1 });
        add(camera, AnimationTrack.FAR_DISTANCE, new float[] { 3 });
        camera.animate(0);
        float[] projection = { 7, 8, 9, 10 };
        check("generic projection keeps parameters", camera.getProjection(projection) ==
              Camera.GENERIC && projection[0] == 7 && projection[1] == 8 &&
              projection[2] == 9 && projection[3] == 10);
        camera.setPerspective(45, 1, 2, 10);
        camera.animate(0);
        camera.getProjection(projection);
        check("perspective clamping", projection[0] > 179 && projection[0] < 180 &&
              projection[2] == Float.MIN_VALUE && projection[3] == 3);

        camera = new Camera();
        camera.setParallel(4, 1, 1, 2);
        add(camera, AnimationTrack.NEAR_DISTANCE, new float[] { 4 });
        add(camera, AnimationTrack.FAR_DISTANCE, new float[] { 5 });
        camera.animate(0);
        camera.getProjection(projection);
        check("animated planes update together", projection[2] == 4 && projection[3] == 5);

        camera.setParallel(4, 1, 3, 2);
        camera.getProjection(projection);
        check("reversed planes", projection[2] == 3 && projection[3] == 2);
        camera.setParallel(4, 1, 2, 2);
        check("equal planes render no pixels", center(quad(new Appearance()), camera) == 0);
        try {
            camera.getProjection(new Transform());
            check("matrix unavailable for equal planes", false);
        } catch (ArithmeticException expected) {
        }
    }

    private void serializedSprite() throws IOException {
        Object3D[] roots = Loader.load(SPRITE_SCENE, 0);
        if (roots.length != 1 || !(roots[0] instanceof Sprite3D)) {
            check("sprite root", false);
            return;
        }
        Sprite3D sprite = (Sprite3D) roots[0];
        float[] translation = new float[3];
        float[] scale = new float[3];
        sprite.getTranslation(translation);
        sprite.getScale(scale);
        check("loaded sprite node", sprite.getUserID() == 42 && sprite.isScaled() &&
              sprite.isRenderingEnabled() && !sprite.isPickingEnabled() &&
              sprite.getAlphaFactor() == .5019608f && sprite.getScope() == 7 &&
              translation[0] == 3 && translation[1] == -2 && translation[2] == 4 &&
              scale[0] == 2 && scale[1] == 1 && scale[2] == 1);
        check("loaded sprite references and crop", sprite.getImage().getUserID() == 6 &&
              sprite.getAppearance() != null && sprite.getAppearance().getUserID() == 9 &&
              sprite.getCropX() == 1 && sprite.getCropY() == 0 &&
              sprite.getCropWidth() == -1 && sprite.getCropHeight() == 1);
        Object userObject = sprite.getUserObject();
        check("loaded sprite has user parameters", userObject instanceof Hashtable);
        if (userObject instanceof Hashtable) {
            Hashtable parameters = (Hashtable) userObject;
            byte[] text = (byte[]) parameters.get(new Integer(7));
            byte[] binary = (byte[]) parameters.get(new Integer(0x8fedcba9));
            check("loaded user parameter IDs and bytes", parameters.size() == 2 &&
                  text != null && text.length == 3 &&
                  text[0] == '3' && text[1] == '2' && text[2] == '0' &&
                  binary != null && binary.length == 2 && binary[0] == 0 && binary[1] == (byte) 0xfe);
        }
        check("loaded image without user parameters", sprite.getImage().getUserObject() == null);
        add(sprite, AnimationTrack.CROP, new float[] { 0, 1 });
        sprite.animate(0);
        check("two-component sprite crop", sprite.getCropX() == 0 && sprite.getCropY() == 1 &&
              sprite.getCropWidth() == -1 && sprite.getCropHeight() == 1);
    }

    private static TriangleStripArray strip() {
        return new TriangleStripArray(0, new int[] { 4 });
    }

    private static VertexBuffer square() {
        VertexArray positions = new VertexArray(4, 3, 1);
        positions.set(0, 4, new byte[] { -1, 1, 0, -1, -1, 0, 1, 1, 0, 1, -1, 0 });
        VertexArray coordinates = new VertexArray(4, 2, 1);
        coordinates.set(0, 4, new byte[] { 0, 0, 0, 1, 1, 0, 1, 1 });
        VertexArray normals = new VertexArray(4, 3, 1);
        normals.set(0, 4, new byte[] { 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1 });
        VertexBuffer vertices = new VertexBuffer();
        vertices.setPositions(positions, 1, null);
        vertices.setNormals(normals);
        vertices.setTexCoords(0, coordinates, 1, null);
        vertices.setTexCoords(1, coordinates, 1, null);
        return vertices;
    }

    private static Mesh quad(Appearance look) {
        return new Mesh(square(), strip(), look);
    }

    private static int center(Mesh mesh, Camera camera) {
        Image target = DirectUtils.createImage(10, 10, 0);
        Graphics3D renderer = Graphics3D.getInstance();
        renderer.bindTarget(target.getGraphics());
        try {
            renderer.clear(null);
            renderer.setCamera(camera, null);
            renderer.render(mesh, null);
        } finally {
            renderer.releaseTarget();
        }
        int[] pixel = new int[1];
        target.getRGB(pixel, 0, 1, 5, 5, 1, 1);
        return pixel[0];
    }

    private static Texture2D texture(byte red, byte blue) {
        Image2D image = new Image2D(Image2D.RGB, 1, 1, new byte[] { red, 0, blue });
        Texture2D texture = new Texture2D(image);
        texture.setBlending(Texture2D.FUNC_REPLACE);
        return texture;
    }

    private void twoTextures() {
        Appearance look = new Appearance();
        look.setTexture(0, texture((byte) 255, (byte) 0));
        look.setTexture(1, texture((byte) 0, (byte) 255));
        check("two texture units draw in order", center(quad(look), new Camera()) == 0xff0000ff);
    }

    private void imageCopyAndZeroBone() {
        Image source = Image.createImage(2, 2);
        Graphics graphics = source.getGraphics();
        graphics.setColor(0xff0000);
        graphics.fillRect(0, 0, 2, 2);
        Image2D copied = new Image2D(Image2D.RGB, source);
        graphics.setColor(0x0000ff);
        graphics.fillRect(0, 0, 2, 2);
        Appearance textured = new Appearance();
        Texture2D texture = new Texture2D(copied);
        texture.setBlending(Texture2D.FUNC_REPLACE);
        textured.setTexture(0, texture);
        check("image copied at construction", center(quad(textured), new Camera()) == 0xffff0000);

        Group skeleton = new Group();
        Group bone = new Group();
        skeleton.addChild(bone);
        Appearance lit = new Appearance();
        lit.setMaterial(new Material());
        SkinnedMesh mesh = new SkinnedMesh(square(), strip(), lit, skeleton);
        mesh.addTransform(bone, 1, 0, 4);
        bone.setScale(0, 0, 0);
        try {
            center(mesh, new Camera());
        } catch (ArithmeticException singular) {
            check("zero-scale bone", false);
        }
    }

    private void morphing() {
        MorphingMesh mesh = new MorphingMesh(square(), new VertexBuffer[] { square(), square() },
                                             strip(), new Appearance());
        mesh.setWeights(new float[] { 0, 1 });
        add(mesh, AnimationTrack.MORPH_WEIGHTS, new float[] { .75f });
        mesh.animate(0);
        float[] weights = new float[2];
        mesh.getWeights(weights);
        check("missing morph weights are zero", weights[0] == .75f && weights[1] == 0);
    }

    protected void startApp() {
        propertyValues();
        weightedTracks();
        trackAttachment();
        cameraAnimation();
        try {
            serializedSprite();
        } catch (IOException invalid) {
            check("load sprite " + invalid, false);
        }
        morphing();
        twoTextures();
        imageCopyAndZeroBone();
        System.out.println("PM-M3G-ANIMATION failures=" + failures);
        notifyDestroyed();
    }

    protected void pauseApp() {}

    protected void destroyApp(boolean unconditional) {}
}
