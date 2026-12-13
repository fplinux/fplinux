// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Hashtable;
import java.util.Vector;
import javax.microedition.lcdui.FPLinuxNokiaImage;
import javax.microedition.lcdui.Graphics;

public class Graphics3D {
    public static final int ANTIALIAS = 2;
    public static final int DITHER = 4;
    public static final int TRUE_COLOR = 8;
    public static final int OVERWRITE = 16;

    private static final Graphics3D INSTANCE = new Graphics3D();
    static final int MAX_DIMENSION = 1024;
    static final int MAX_LIGHTS = 8;

    private final Vector lights = new Vector();
    private final Transform view = new Transform();
    private final Rasterizer raster = new Rasterizer();

    // Rendering reuses these instead of allocating per node and mesh. Every
    // render call refills the transform pool from its start; nothing taken
    // from it is kept after that call.
    private final Transform identity = new Transform();
    private final Transform local = new Transform();
    private final Transform cameraInverse = new Transform();
    private final Transform cameraTransform = new Transform();
    private final Transform sceneProjection = new Transform();
    private final Transform screen = new Transform();
    private final Transform modelView = new Transform();
    private final Vector surfaces = new Vector();
    private final Vector surfacePool = new Vector();
    private final Vector transformPool = new Vector();
    private int transformsUsed;
    private Object target;
    private int targetFormat;
    private int originX, originY, clipX, clipY, width, height;
    private boolean hasAlpha;
    private Camera camera;
    private int viewportX, viewportY, viewportWidth, viewportHeight;
    private int hints;
    private boolean depthBuffer;
    private float depthNear, depthFar = 1;

    private Graphics3D() {}

    public static final Graphics3D getInstance() {
        return INSTANCE;
    }

    public void bindTarget(Object value) {
        bindTarget(value, true, 0);
    }

    public void bindTarget(Object value, boolean depthBuffer, int hints) {
        synchronized (Object3D.STATE_LOCK) {
            if (target != null) throw new IllegalStateException("target already bound");
        }
        if (value == null) throw new NullPointerException();
        // Rendering hints are advisory. The color buffer still preserves the target.
        if ((hints & ~(ANTIALIAS | DITHER | TRUE_COLOR | OVERWRITE)) != 0) {
            throw new IllegalArgumentException("rendering hints");
        }
        if (value instanceof Graphics) {
            Graphics graphics = (Graphics) value;
            synchronized (graphics) {
                synchronized (Object3D.STATE_LOCK) {
                    if (target != null) throw new IllegalStateException("target already bound");
                    bindGraphicsLocked(graphics, depthBuffer, hints);
                }
            }
        } else if (value instanceof Image2D) {
            synchronized (Object3D.STATE_LOCK) {
                if (target != null) throw new IllegalStateException("target already bound");
                bindImageLocked((Image2D) value, depthBuffer, hints);
            }
        } else {
            throw new IllegalArgumentException("Graphics target");
        }
    }

    private void bindGraphicsLocked(Graphics graphics, boolean depthBuffer, int hints) {
        if (FPLinuxNokiaImage.width(graphics) > MAX_DIMENSION ||
                FPLinuxNokiaImage.height(graphics) > MAX_DIMENSION) {
            throw new IllegalArgumentException("target dimensions");
        }
        originX = graphics.getTranslateX();
        originY = graphics.getTranslateY();
        clipX = graphics.getClipX() + originX;
        clipY = graphics.getClipY() + originY;
        width = graphics.getClipWidth();
        height = graphics.getClipHeight();
        hasAlpha = FPLinuxNokiaImage.hasAlpha(graphics);
        raster.bind(width, height, depthBuffer);
        raster.viewport(0, 0, width, height);
        viewportX = graphics.getClipX();
        viewportY = graphics.getClipY();
        viewportWidth = width;
        viewportHeight = height;
        this.depthBuffer = depthBuffer;
        this.hints = hints;
        targetFormat = Image2D.RGB;
        if (width != 0 && height != 0) {
            FPLinuxNokiaImage.read(graphics, raster.pixels, 0, width,
                clipX - originX, clipY - originY, width, height);
            if (depthBuffer) raster.resetDepth();
        }
        target = graphics;
    }

    private void bindImageLocked(Image2D image, boolean depthBuffer, int hints) {
        if (!image.mutableInternal() ||
                (image.formatInternal() != Image2D.RGB && image.formatInternal() != Image2D.RGBA)) {
            throw new IllegalArgumentException("image target");
        }
        if (image.widthInternal() > MAX_DIMENSION || image.heightInternal() > MAX_DIMENSION) {
            throw new IllegalArgumentException("target dimensions");
        }
        originX = originY = clipX = clipY = 0;
        width = image.widthInternal();
        height = image.heightInternal();
        hasAlpha = image.formatInternal() == Image2D.RGBA;
        raster.bind(width, height, depthBuffer);
        raster.viewport(0, 0, width, height);
        viewportX = viewportY = 0;
        viewportWidth = width;
        viewportHeight = height;
        this.depthBuffer = depthBuffer;
        this.hints = hints;
        targetFormat = image.formatInternal();
        System.arraycopy(image.pixels(), 0, raster.pixels, 0, width * height);
        if (depthBuffer) raster.resetDepth();
        target = image;
    }

    public void releaseTarget() {
        Object captured;
        synchronized (Object3D.STATE_LOCK) {
            captured = target;
            if (captured == null) return;
            if (!(captured instanceof Graphics)) {
                try {
                    releaseImageLocked((Image2D) captured);
                } finally {
                    target = null;
                }
                return;
            }
        }
        Graphics graphics = (Graphics) captured;
        synchronized (graphics) {
            synchronized (Object3D.STATE_LOCK) {
                if (target != captured) return;
                try {
                    if (width != 0 && height != 0) {
                        FPLinuxNokiaImage.writeComposited(graphics, raster.pixels, 0,
                            width, clipX, clipY, width, height);
                    }
                } finally {
                    target = null;
                }
            }
        }
    }

    private void releaseImageLocked(Image2D image) {
        if (width != 0 && height != 0) {
            int[] base = image.pixels();
            System.arraycopy(raster.pixels, 0, base, 0, width * height);
            if (image.formatInternal() == Image2D.RGB) {
                // The RGB format has no alpha channel: a translucent
                // source must still leave an opaque stored base.
                for (int i = 0; i < width * height; i++) {
                    base[i] |= 0xff000000;
                }
            }
            image.invalidateLevels();
        }
    }

    public void setViewport(int x, int y, int width, int height) {
        if (width <= 0 || height <= 0 || width > MAX_DIMENSION ||
                height > MAX_DIMENSION) {
            throw new IllegalArgumentException("viewport");
        }
        synchronized (Object3D.STATE_LOCK) {
            raster.viewport(position((long) originX + x - clipX),
                            position((long) originY + y - clipY), width, height);
            viewportX = x;
            viewportY = y;
            viewportWidth = width;
            viewportHeight = height;
        }
    }

    public int getViewportX() {
        synchronized (Object3D.STATE_LOCK) {
            return viewportX;
        }
    }

    public int getViewportY() {
        synchronized (Object3D.STATE_LOCK) {
            return viewportY;
        }
    }

    public int getViewportWidth() {
        synchronized (Object3D.STATE_LOCK) {
            return viewportWidth;
        }
    }

    public int getViewportHeight() {
        synchronized (Object3D.STATE_LOCK) {
            return viewportHeight;
        }
    }

    public void setDepthRange(float near, float far) {
        if (!(near >= 0 && near <= 1 && far >= 0 && far <= 1)) {
            throw new IllegalArgumentException("depth range");
        }
        synchronized (Object3D.STATE_LOCK) {
            depthNear = near;
            depthFar = far;
            raster.depthRange(near, far);
        }
    }

    public float getDepthRangeNear() {
        synchronized (Object3D.STATE_LOCK) {
            return depthNear;
        }
    }

    public float getDepthRangeFar() {
        synchronized (Object3D.STATE_LOCK) {
            return depthFar;
        }
    }

    public Object getTarget() {
        synchronized (Object3D.STATE_LOCK) {
            return target;
        }
    }

    public boolean isDepthBufferEnabled() {
        synchronized (Object3D.STATE_LOCK) {
            return target != null && depthBuffer;
        }
    }

    public int getHints() {
        synchronized (Object3D.STATE_LOCK) {
            return target == null ? 0 : hints;
        }
    }

    // Limits of the software renderer: it has none beyond memory, so these are
    // the sizes typical content stays within.
    public static final Hashtable getProperties() {
        Hashtable properties = new Hashtable();
        properties.put("supportAntialiasing", Boolean.FALSE);
        properties.put("supportTrueColor", Boolean.FALSE);
        properties.put("supportDithering", Boolean.FALSE);
        properties.put("supportMipmapping", Boolean.TRUE);
        properties.put("supportPerspectiveCorrection", Boolean.TRUE);
        properties.put("supportLocalCameraLighting", Boolean.TRUE);
        properties.put("maxLights", new Integer(MAX_LIGHTS));
        properties.put("maxViewportWidth", new Integer(MAX_DIMENSION));
        properties.put("maxViewportHeight", new Integer(MAX_DIMENSION));
        properties.put("maxViewportDimension", new Integer(MAX_DIMENSION));
        properties.put("maxTextureDimension", new Integer(MAX_DIMENSION));
        properties.put("maxSpriteCropDimension", new Integer(Sprite3D.MAX_CROP_DIMENSION));
        properties.put("maxTransformsPerVertex",
            new Integer(SkinnedMesh.MAX_TRANSFORMS_PER_VERTEX));
        properties.put("numTextureUnits", new Integer(2));
        return properties;
    }

    private static int position(long coordinate) {
        return (int) Math.max(Integer.MIN_VALUE, Math.min(Integer.MAX_VALUE, coordinate));
    }

    public void setCamera(Camera value, Transform transform) {
        synchronized (Object3D.STATE_LOCK) {
            Transform pose = transform == null ? identity : transform;
            cameraInverse.copyInternal(pose);
            cameraInverse.invert();
            view.copyInternal(cameraInverse);
            cameraTransform.copyInternal(pose);
            camera = value;
        }
    }

    public Camera getCamera(Transform transform) {
        synchronized (Object3D.STATE_LOCK) {
            if (transform != null) {
                System.arraycopy(cameraTransform.matrix, 0, transform.matrix, 0, 16);
            }
            return camera;
        }
    }

    public int addLight(Light value, Transform transform) {
        if (value == null) throw new NullPointerException();
        synchronized (Object3D.STATE_LOCK) {
            lights.addElement(new SceneLight(value, transform == null ? identity : transform));
            return lights.size() - 1;
        }
    }

    public void setLight(int index, Light value, Transform transform) {
        synchronized (Object3D.STATE_LOCK) {
            if (index < 0 || index >= lights.size()) throw new IndexOutOfBoundsException();
            lights.setElementAt(value == null ? null :
                new SceneLight(value, transform == null ? identity : transform), index);
        }
    }

    public int getLightCount() {
        synchronized (Object3D.STATE_LOCK) {
            return lights.size();
        }
    }

    public Light getLight(int index, Transform transform) {
        synchronized (Object3D.STATE_LOCK) {
            if (index < 0 || index >= lights.size()) throw new IndexOutOfBoundsException();
            SceneLight slot = (SceneLight) lights.elementAt(index);
            if (slot == null) {
                if (transform != null) transform.identityInternal();
                return null;
            }
            if (transform != null) {
                System.arraycopy(slot.transform.matrix, 0, transform.matrix, 0, 16);
            }
            return slot.light;
        }
    }

    public void resetLights() {
        synchronized (Object3D.STATE_LOCK) {
            lights.removeAllElements();
        }
    }

    public void clear(Background background) {
        synchronized (Object3D.STATE_LOCK) {
            requireTarget();
            if (background != null && background.image != null &&
                    background.image.formatInternal() != targetFormat) {
                throw new IllegalArgumentException("background format");
            }
            raster.clear(background, hasAlpha);
        }
    }

    public void render(World world) {
        synchronized (Object3D.STATE_LOCK) {
            requireTarget();
            Camera active = world.activeCameraInternal();
            if (active == null) throw new IllegalStateException("world has no camera");
            if (!contains(world, active)) {
                throw new IllegalStateException("active camera outside world");
            }
            Background background = world.backgroundInternal();
            if (background != null && background.image != null &&
                    background.image.formatInternal() != targetFormat) {
                throw new IllegalStateException("background format");
            }
            transformsUsed = 0;
            setCamera(active, relativeTo(active, world));
            resetLights();
            collectLights(world, identity);
            clear(background);
            drawScene(world, identity);
        }
    }

    public void render(Node node, Transform transform) {
        synchronized (Object3D.STATE_LOCK) {
            requireCamera();
            if (node == null) throw new NullPointerException();
            if (!(node instanceof Sprite3D) && !(node instanceof Mesh) &&
                    !(node instanceof Group)) {
                throw new IllegalArgumentException("node type");
            }
            transformsUsed = 0;
            drawScene(node, transform == null ? identity : transform);
        }
    }

    public void render(VertexBuffer vertices, IndexBuffer indices, Appearance appearance,
                       Transform transform) {
        render(vertices, indices, appearance, transform, -1);
    }

    public void render(VertexBuffer vertices, IndexBuffer indices, Appearance appearance,
                       Transform transform, int scope) {
        synchronized (Object3D.STATE_LOCK) {
            requireCamera();
            if (vertices == null || indices == null || appearance == null) {
                throw new NullPointerException();
            }
            if ((camera.scope & scope) == 0) return;
            draw(vertices, indices, appearance, transform == null ? identity : transform,
                 viewProjection(), 1, scope, null);
        }
    }

    private void requireTarget() {
        if (target == null) throw new IllegalStateException("target unavailable");
    }

    private void requireCamera() {
        requireTarget();
        if (camera == null) throw new IllegalStateException("camera unavailable");
    }

    private Transform viewProjection() {
        sceneProjection.copyInternal(camera.projection);
        sceneProjection.postMultiply(view);
        return sceneProjection;
    }

    private void draw(VertexBuffer vertices, IndexBuffer indices, Appearance look,
                      Transform model, Transform projection, float alpha, int scope,
                      Mesh mesh) {
        if (!camera.hasViewVolume()) return;
        screen.copyInternal(projection);
        screen.postMultiply(model);
        try {
            raster.draw(vertices, (TriangleStripArray) indices, look, screen, model, view,
                        alpha, lights, scope, mesh);
        } finally {
            // The raster selection must not keep Light/World references after a draw.
            raster.releaseLights();
        }
    }

    private Transform place(Node node, Transform parent) {
        node.compositeTransform(local);
        if (transformsUsed == transformPool.size()) {
            transformPool.addElement(new Transform());
        }
        Transform result = (Transform) transformPool.elementAt(transformsUsed++);
        result.copyInternal(parent);
        result.postMultiply(local);
        return result;
    }

    private Transform relativeTo(Node node, Node root) {
        if (node == root) return identity;
        if (node == null) throw new IllegalStateException("camera outside world");
        return place(node, relativeTo(node.parent, root));
    }

    private static boolean contains(Node root, Node node) {
        for (Node current = node; current != null; current = current.parent) {
            if (current == root) return true;
        }
        return false;
    }

    private void collectLights(Node node, Transform transform) {
        if (!node.rendering) return;
        if (node instanceof Light) addLight((Light) node, transform);
        if (node instanceof SkinnedMesh) {
            Group skeleton = ((SkinnedMesh) node).skeletonInternal();
            collectLights(skeleton, place(skeleton, transform));
        } else if (node instanceof Group) {
            Group group = (Group) node;
            for (int i = 0; i < group.childCountInternal(); i++) {
                Node child = group.childInternal(i);
                collectLights(child, place(child, transform));
            }
        }
    }

    private void drawScene(Node node, Transform transform) {
        if (!camera.hasViewVolume()) return;
        try {
            collectSurfaces(node, transform, 1f, surfaces);
            Transform projection = viewProjection();
            for (int i = 0; i < surfaces.size(); i++) {
                Surface surface = (Surface) surfaces.elementAt(i);
                if (surface.node instanceof Sprite3D) {
                    modelView.copyInternal(view);
                    modelView.postMultiply(surface.model);
                    raster.drawSprite((Sprite3D) surface.node, surface.look, modelView,
                                      camera.projection, surface.alpha);
                } else {
                    Mesh mesh = (Mesh) surface.node;
                    draw(mesh.vertices, mesh.indices[surface.index], surface.look,
                         surface.model, projection, surface.alpha, mesh.scope, mesh);
                }
            }
        } finally {
            // Do not keep the scene reachable after rendering.
            for (int i = 0; i < surfaces.size(); i++) {
                Surface surface = (Surface) surfaces.elementAt(i);
                surface.node = null;
                surface.look = null;
                surface.model = null;
            }
            surfaces.removeAllElements();
        }
    }

    private void collectSurfaces(Node node, Transform model, float alpha, Vector out) {
        if (!node.rendering) return;
        alpha *= node.alpha;
        if (node instanceof SkinnedMesh) {
            Group skeleton = ((SkinnedMesh) node).skeletonInternal();
            collectSurfaces(skeleton, place(skeleton, model), alpha, out);
        }
        if (node instanceof Mesh) {
            if ((node.scope & camera.scope) == 0) return;
            Mesh mesh = (Mesh) node;
            for (int i = 0; i < mesh.appearances.length; i++) {
                addSurface(node, i, mesh.appearances[i], model, alpha, out);
            }
        } else if (node instanceof Sprite3D) {
            if ((node.scope & camera.scope) == 0) return;
            addSurface(node, 0, ((Sprite3D) node).appearanceInternal(), model, alpha, out);
        } else if (node instanceof Group) {
            Group group = (Group) node;
            for (int i = 0; i < group.childCountInternal(); i++) {
                Node child = group.childInternal(i);
                collectSurfaces(child, place(child, model), alpha, out);
            }
        }
    }

    private void addSurface(Node node, int index, Appearance look, Transform model,
                            float alpha, Vector out) {
        if (look == null) return;
        int position = out.size();
        while (position > 0 && precedes(look, ((Surface) out.elementAt(position - 1)).look)) {
            position--;
        }
        // The collected surfaces are the first out.size() pool entries.
        if (out.size() == surfacePool.size()) surfacePool.addElement(new Surface());
        Surface surface = (Surface) surfacePool.elementAt(out.size());
        surface.node = node;
        surface.index = index;
        surface.look = look;
        surface.model = model;
        surface.alpha = alpha;
        out.insertElementAt(surface, position);
    }

    private static boolean precedes(Appearance a, Appearance b) {
        if (a.layer != b.layer) return a.layer < b.layer;
        return !blended(a) && blended(b);
    }

    private static boolean blended(Appearance look) {
        return look.compositing != null && look.compositing.blend != CompositingMode.REPLACE;
    }

    static void normalize(float[] vector) {
        float length = (float) Math.sqrt(vector[0] * vector[0] +
            vector[1] * vector[1] + vector[2] * vector[2]);
        if (length != 0) {
            for (int axis = 0; axis < 3; axis++) vector[axis] /= length;
        }
    }

    static final class SceneLight {
        final Light light;
        final Transform transform = new Transform();

        SceneLight(Light light, Transform pose) {
            this.light = light;
            transform.copyInternal(pose);
        }
    }

    private static final class Surface {
        Node node;
        int index;
        Appearance look;
        Transform model;
        float alpha;
    }
}
