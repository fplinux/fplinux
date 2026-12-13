// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import com.sun.midp.io.HttpUrl;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.Hashtable;
import java.util.Vector;
import javax.microedition.io.Connection;
import javax.microedition.io.Connector;
import javax.microedition.io.HttpConnection;
import javax.microedition.io.InputConnection;
import javax.microedition.lcdui.Image;

public class Loader {
    private static final byte[] SIGNATURE = {
        (byte) 0xab, 'J', 'S', 'R', '1', '8', '4', (byte) 0xbb, 13, 10, 26, 10,
    };
    private static final byte[] PNG_SIGNATURE = {
        (byte) 0x89, 'P', 'N', 'G', 13, 10, 26, 10,
    };
    private static final int RESOURCE_BASE = 0, URI_BASE = 1, NO_BASE = 2;
    private final String base;
    private final int baseKind;
    private final Hashtable loading;
    private final Vector chunks = new Vector();
    private Object3D[] objects;
    private boolean[] referenced;

    private Loader(String base, int baseKind, Hashtable loading) {
        this.base = base;
        this.baseKind = baseKind;
        this.loading = loading;
        chunks.addElement(null);
    }

    public static Object3D[] load(String name) throws IOException {
        if (name == null) {
            throw new NullPointerException();
        }
        if (hasScheme(name)) {
            return resource(normalizeUri(name), URI_BASE, new Hashtable());
        }
        return resource(resourcePath(name), RESOURCE_BASE, new Hashtable());
    }

    private static Object3D[] resource(String location, int kind, Hashtable loading)
            throws IOException {
        String key = (kind == URI_BASE ? "uri:" : "file:") + location;
        if (loading.put(key, key) != null) throw new IOException("cyclic M3G resource");
        try {
            byte[] data = read(location, kind);
            String base = location;
            return new Loader(base, kind, loading).decode(data, 0);
        } finally {
            loading.remove(key);
        }
    }

    private static byte[] read(String location, int kind) throws IOException {
        if (kind == RESOURCE_BASE) {
            InputStream stream = Loader.class.getResourceAsStream(location);
            if (stream == null) throw new IOException("missing M3G resource " + location);
            try {
                return readFully(stream);
            } finally {
                stream.close();
            }
        }
        Connection connection;
        try {
            connection = Connector.open(location, Connector.READ);
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G transport " + location);
        }
        try {
            if (!(connection instanceof InputConnection)) {
                throw new IOException("unsupported M3G transport " + location);
            }
            if (connection instanceof HttpConnection) {
                int status = ((HttpConnection) connection).getResponseCode();
                if (status != HttpConnection.HTTP_OK &&
                        status != HttpConnection.HTTP_NOT_AUTHORITATIVE) {
                    throw new IOException("M3G HTTP status " + status);
                }
            }
            screenContentType(connection);
            InputStream stream = ((InputConnection) connection).openInputStream();
            try {
                return readFully(stream);
            } finally {
                stream.close();
            }
        } finally {
            try {
                connection.close();
            } catch (IOException ignored) {
                // The data or the read error is the primary result.
            }
        }
    }

    private static void screenContentType(Connection connection) throws IOException {
        if (!(connection instanceof HttpConnection)) return;
        String type = ((HttpConnection) connection).getType();
        if (type == null) return;
        int separator = type.indexOf(';');
        if (separator >= 0) type = type.substring(0, separator);
        type = type.trim();
        // A generic octet-stream does not identify a format, so the signature
        // still decides; other types are rejected before the body is read.
        if (type.length() == 0 || "application/octet-stream".equalsIgnoreCase(type) ||
                "application/m3g".equalsIgnoreCase(type) || "image/png".equalsIgnoreCase(type)) {
            return;
        }
        throw new IOException("unsupported M3G content type " + type);
    }

    private static byte[] readFully(InputStream stream) throws IOException {
        ByteArrayOutputStream contents = new ByteArrayOutputStream();
        byte[] page = new byte[2048];
        int length;
        while ((length = stream.read(page)) >= 0) contents.write(page, 0, length);
        return contents.toByteArray();
    }

    public static Object3D[] load(byte[] data, int offset) throws IOException {
        if (data == null) throw new NullPointerException();
        if (offset < 0 || offset >= data.length) throw new IndexOutOfBoundsException();
        return new Loader(null, NO_BASE, new Hashtable()).decode(data, offset);
    }

    private static String resourcePath(String name) throws IOException {
        if (name.indexOf(':') >= 0) throw new IOException("M3G resource URL");
        Vector parts = new Vector();
        for (int start = 0; start <= name.length();) {
            int slash = name.indexOf('/', start);
            int end = slash < 0 ? name.length() : slash;
            String part = name.substring(start, end);
            if ("..".equals(part)) {
                if (parts.size() == 0) throw new IOException("M3G resource path");
                parts.removeElementAt(parts.size() - 1);
            } else if (part.length() != 0 && !".".equals(part)) {
                parts.addElement(part);
            }
            start = end + 1;
        }
        StringBuffer path = new StringBuffer();
        for (int i = 0; i < parts.size(); i++) path.append('/').append(parts.elementAt(i));
        if (path.length() == 0) throw new IOException("empty M3G resource path");
        return path.toString();
    }

    private static String resourceDirectory(String path) {
        return path.substring(0, path.lastIndexOf('/') + 1);
    }

    // External references from JAR resources are URIs, so path escapes name the
    // actual JAR entry; direct load(String) names remain literal.
    private static String percentDecode(String value) throws IOException {
        if (value.indexOf('%') < 0) return value;
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        for (int i = 0; i < value.length();) {
            char item = value.charAt(i);
            if (item == '%') {
                if (i + 2 >= value.length()) throw new IOException("invalid M3G URI");
                int high = hex(value.charAt(i + 1));
                int low = hex(value.charAt(i + 2));
                if (high < 0 || low < 0) throw new IOException("invalid M3G URI");
                bytes.write(high << 4 | low);
                i += 3;
            } else {
                if (item > 127) throw new IOException("invalid M3G URI");
                bytes.write(item);
                i++;
            }
        }
        return new String(bytes.toByteArray(), "UTF-8");
    }

    private static String uriPathPart(String uri) {
        for (int i = 0; i < uri.length(); i++) {
            char item = uri.charAt(i);
            if (item == '?' || item == '#') return uri.substring(0, i);
        }
        return uri;
    }

    private static int hex(char value) {
        if (value >= '0' && value <= '9') return value - '0';
        if (value >= 'a' && value <= 'f') return value - 'a' + 10;
        if (value >= 'A' && value <= 'F') return value - 'A' + 10;
        return -1;
    }

    private static boolean hasScheme(String name) {
        return schemeEnd(name) >= 0;
    }

    private static int schemeEnd(String name) {
        for (int i = 0; i < name.length(); i++) {
            char value = name.charAt(i);
            if (value == ':') return i > 0 ? i : -1;
            if (i == 0) {
                if (!isAlpha(value)) return -1;
            } else if (!(isAlpha(value) || (value >= '0' && value <= '9') ||
                         value == '+' || value == '-' || value == '.')) {
                return -1;
            }
        }
        return -1;
    }

    private static boolean isAlpha(char value) {
        return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z');
    }

    private static String lowerAscii(String value) {
        StringBuffer result = new StringBuffer(value.length());
        for (int i = 0; i < value.length(); i++) {
            char item = value.charAt(i);
            result.append(item >= 'A' && item <= 'Z' ? (char) (item + 'a' - 'A') : item);
        }
        return result.toString();
    }

    // The one-argument HttpUrl constructor scans for :// and would mistake a
    // scheme inside a query value for the reference scheme. The two-argument
    // constructor receives the scheme explicitly, or null for a relative URI.
    private static HttpUrl parseUri(String value) throws IOException {
        try {
            int end = schemeEnd(value);
            HttpUrl url = end < 0 ? new HttpUrl(null, value)
                : new HttpUrl(value.substring(0, end), value.substring(end + 1));
            return url;
        } catch (IllegalArgumentException invalid) {
            throw new IOException("invalid M3G URI");
        }
    }

    private static String normalizeUri(String uri) throws IOException {
        return uriString(parseUri(uri));
    }

    private static String uriString(HttpUrl url) {
        if (url.scheme != null) url.scheme = lowerAscii(url.scheme);
        url.path = normalizePath(url.path);
        url.fragment = null;
        return url.toString();
    }

    // Relative references resolve against the containing document. Same-origin
    // absolute paths keep the base scheme and authority. Only a reference with
    // its own path drops the base query; empty and fragment-only references
    // inherit it.
    private static String resolveUri(String base, String reference) throws IOException {
        HttpUrl baseUrl = parseUri(base);
        HttpUrl url = parseUri(reference);
        if (url.scheme != null) return uriString(url);
        if (url.authority != null) {
            url.scheme = baseUrl.scheme;
            return uriString(url);
        }
        String basePath = baseUrl.path;
        if (basePath == null || basePath.length() == 0) basePath = "/";
        url.scheme = baseUrl.scheme;
        url.authority = baseUrl.authority;
        if (url.path == null || url.path.length() == 0) {
            url.path = basePath;
            if (url.query == null) url.query = baseUrl.query;
        } else if (url.path.charAt(0) != '/') {
            int slash = basePath.lastIndexOf('/');
            url.path = (slash < 0 ? "/" : basePath.substring(0, slash + 1)) + url.path;
        }
        return uriString(url);
    }

    // RFC 3986 remove_dot_segments. Internal duplicate slashes are part of the
    // path, and a terminal dot segment leaves a trailing slash. CLDC has no
    // StringBuffer search or substring methods, so the input is a String.
    private static String normalizePath(String path) {
        if (path == null || path.length() == 0) return path;
        int position = 0;
        StringBuffer output = new StringBuffer();
        while (position < path.length()) {
            if (matches(path, position, "../")) {
                position += 3;
            } else if (matches(path, position, "./")) {
                position += 2;
            } else if (matches(path, position, "/./")) {
                position += 2;
            } else if (position + 2 == path.length() && path.charAt(position) == '/' &&
                       path.charAt(position + 1) == '.') {
                output.append('/');
                position += 2;
            } else if (matches(path, position, "/../")) {
                position += 3;
                removeLastSegment(output);
            } else if (position + 3 == path.length() && path.charAt(position) == '/' &&
                       path.charAt(position + 1) == '.' && path.charAt(position + 2) == '.') {
                removeLastSegment(output);
                output.append('/');
                position += 3;
            } else if (position + 1 == path.length() && path.charAt(position) == '.') {
                position += 1;
            } else if (position + 2 == path.length() && path.charAt(position) == '.' &&
                       path.charAt(position + 1) == '.') {
                position += 2;
            } else {
                int end = path.charAt(position) == '/' ? path.indexOf('/', position + 1) :
                    path.indexOf('/', position);
                if (end < 0) end = path.length();
                output.append(path.substring(position, end));
                position = end;
            }
        }
        return output.toString();
    }

    private static boolean matches(String value, int offset, String prefix) {
        if (offset + prefix.length() > value.length()) return false;
        for (int i = 0; i < prefix.length(); i++) {
            if (value.charAt(offset + i) != prefix.charAt(i)) return false;
        }
        return true;
    }

    private static void removeLastSegment(StringBuffer value) {
        for (int i = value.length() - 1; i >= 0; i--) {
            if (value.charAt(i) == '/') {
                value.setLength(i);
                return;
            }
        }
        value.setLength(0);
    }

    private Object3D[] decode(byte[] data, int offset) throws IOException {
        Reader file = new Reader(data, offset, data.length);
        if (matches(data, offset, PNG_SIGNATURE)) {
            int format = pngFormat(data, offset, data.length - offset);
            try {
                Image image = Image.createImage(data, offset, data.length - offset);
                return new Object3D[] { new Image2D(format, image) };
            } catch (IllegalArgumentException invalid) {
                throw new IOException("invalid M3G PNG");
            }
        }
        for (int i = 0; i < SIGNATURE.length; i++) {
            if (file.byteValue() != (SIGNATURE[i] & 255)) throw new IOException("M3G signature");
        }
        if (file.remaining() == 0 || data[file.offset] != 0) throw new IOException("M3G header");
        Reader headerSection = readSection(file);
        if (headerSection.byteValue() != 0) throw new IOException("M3G header object");
        Reader header = headerSection.slice(headerSection.length());
        if (headerSection.remaining() != 0 || header.byteValue() != 1 ||
                header.byteValue() != 0) throw new IOException("M3G header version");
        boolean hasExternalReferences = header.bool();
        int size = header.length();
        header.skip(4);
        header.string();
        if (header.remaining() != 0 || size < file.offset - offset || size > data.length - offset) {
            throw new IOException("M3G file length");
        }
        chunks.addElement(null);
        file = new Reader(data, file.offset, offset + size);
        int sectionIndex = 0;
        boolean externalSection = false;
        while (file.remaining() != 0) {
            Reader section = readSection(file);
            sectionIndex++;
            boolean external = false, sceneObjects = false;
            while (section.remaining() != 0) {
                int type = section.byteValue();
                if (type == 0) throw new IOException("duplicate M3G header");
                if (type == 255) external = true;
                else sceneObjects = true;
                chunks.addElement(new Chunk(type, section.slice(section.length())));
            }
            if (sectionIndex == 1) {
                // External references occupy their own section directly after
                // the header, before any scene objects.
                if (external && sceneObjects) {
                    throw new IOException("M3G external reference section");
                }
                externalSection = external;
            } else if (external) {
                throw new IOException("M3G external reference section");
            }
        }
        if (hasExternalReferences != externalSection) {
            throw new IOException("M3G external reference flag");
        }
        if (chunks.size() <= 2) throw new IOException("empty M3G file");
        objects = new Object3D[chunks.size()];
        referenced = new boolean[objects.length];
        for (int i = 2; i < objects.length; i++) object(i);
        Vector roots = new Vector();
        for (int i = 2; i < objects.length; i++) {
            if (objects[i] != null && !referenced[i]) {
                roots.addElement(objects[i]);
            }
        }
        Object3D[] result = new Object3D[roots.size()];
        roots.copyInto(result);
        return result;
    }

    private static boolean matches(byte[] data, int offset, byte[] signature) {
        if (data.length - offset < signature.length) return false;
        for (int i = 0; i < signature.length; i++) {
            if (data[offset + i] != signature[i]) return false;
        }
        return true;
    }

    // The PNG color type and a tRNS chunk before the image data select the
    // Image2D pixel format, as required by the Loader specification.
    private static int pngFormat(byte[] data, int offset, int length) throws IOException {
        int position = offset + PNG_SIGNATURE.length;
        int end = offset + length;
        int colorType = -1;
        boolean transparency = false;
        while (position <= end - 12) {
            long chunkLength = ((long) (data[position] & 255) << 24) |
                ((long) (data[position + 1] & 255) << 16) |
                ((long) (data[position + 2] & 255) << 8) | (data[position + 3] & 255);
            if (chunkLength > end - position - 12) throw new IOException("invalid M3G PNG");
            boolean header = data[position + 4] == 'I' && data[position + 5] == 'H' &&
                data[position + 6] == 'D' && data[position + 7] == 'R';
            boolean imageData = data[position + 4] == 'I' && data[position + 5] == 'D' &&
                data[position + 6] == 'A' && data[position + 7] == 'T';
            boolean transparent = data[position + 4] == 't' && data[position + 5] == 'R' &&
                data[position + 6] == 'N' && data[position + 7] == 'S';
            if (header) {
                if (chunkLength != 13) throw new IOException("invalid M3G PNG");
                colorType = data[position + 8 + 9] & 255;
            } else if (transparent) {
                transparency = true;
            } else if (imageData) {
                break;
            }
            position += 12 + (int) chunkLength;
        }
        switch (colorType) {
            case 0: return transparency ? Image2D.LUMINANCE_ALPHA : Image2D.LUMINANCE;
            case 2: return transparency ? Image2D.RGBA : Image2D.RGB;
            case 3: return transparency ? Image2D.RGBA : Image2D.RGB;
            case 4: return Image2D.LUMINANCE_ALPHA;
            case 6: return Image2D.RGBA;
            default: throw new IOException("invalid M3G PNG color type");
        }
    }

    private static Reader readSection(Reader file) throws IOException {
        int start = file.offset;
        int compression = file.byteValue();
        int total = file.length();
        int length = file.length();
        if (total < 13 || compression > 1 || compression == 0 && length != total - 13) {
            throw new IOException("M3G section header");
        }
        Reader payload = file.slice(total - 13);
        if (file.intValue() != checksum0(file.data, start, total - 4)) {
            throw new IOException("M3G section checksum");
        }
        if (compression == 0) return payload;
        byte[] data = new byte[length];
        if (length != 0 && !inflate0(file.data, payload.offset, payload.remaining(), data)) {
            throw new IOException("M3G compressed section");
        }
        return new Reader(data, 0, length);
    }

    private static native int checksum0(byte[] data, int offset, int length);

    private static native boolean inflate0(byte[] source, int offset, int length, byte[] dest);

    private Object3D reference(Reader reader) throws IOException {
        return reference(reader.length());
    }

    // ObjectIndex must name an object that has already been created in file
    // order; entries still being decoded or not yet reached are invalid.
    private Object3D reference(int index) throws IOException {
        if (index == 0) return null;
        if (index == 1 || index >= objects.length || objects[index] == null) {
            throw new IOException("M3G object index");
        }
        referenced[index] = true;
        return objects[index];
    }

    private Object3D optionalReference(Reader reader, Class type, String message)
            throws IOException {
        Object3D value = reference(reader);
        if (value != null && !type.isInstance(value)) throw new IOException(message);
        return value;
    }

    private Object3D requiredReference(Reader reader, Class type, String message)
            throws IOException {
        Object3D value = optionalReference(reader, type, message);
        if (value == null) throw new IOException(message);
        return value;
    }

    private Object3D object(int index) throws IOException {
        if (objects[index] != null) return objects[index];
        Chunk chunk = (Chunk) chunks.elementAt(index);
        Reader reader = chunk.reader;
        Object3D result;
        if (chunk.type == 255) {
            result = external(reader.string());
        } else {
            int id = reader.intValue();
            int[] tracks = reader.indices();
            int parameters = reader.length();
            Hashtable userParameters = null;
            if (parameters != 0) {
                userParameters = new Hashtable();
                for (int i = 0; i < parameters; i++) {
                    Integer key = new Integer(reader.intValue());
                    if (userParameters.put(key, reader.byteArray()) != null) {
                        throw new IOException("duplicate M3G user parameter ID");
                    }
                }
            }
            try {
                result = construct(chunk.type, reader);
            } catch (IllegalArgumentException invalid) {
                throw new IOException("M3G object parameters");
            } catch (IndexOutOfBoundsException invalid) {
                throw new IOException("M3G object parameters");
            }
            result.setUserID(id);
            result.setUserObject(userParameters);
            objects[index] = result;
            for (int i = 0; i < tracks.length; i++) {
                int track = tracks[i];
                Object3D value = reference(track);
                if (!(value instanceof AnimationTrack)) {
                    throw new IOException("M3G animation track reference");
                }
                try {
                    result.addAnimationTrack((AnimationTrack) value);
                } catch (IllegalArgumentException invalid) {
                    throw new IOException("M3G animation track for object");
                }
            }
        }
        objects[index] = result;
        return result;
    }

    private Object3D external(String uri) throws IOException {
        String location;
        int kind;
        if (hasScheme(uri)) {
            location = normalizeUri(uri);
            kind = URI_BASE;
        } else if (baseKind == NO_BASE) {
            throw new IOException("relative M3G external reference");
        } else if (baseKind == RESOURCE_BASE) {
            String reference = uriPathPart(uri);
            // A network-path reference is not a classpath location. Check the
            // literal separator before decoding, so escaped names stay names.
            if (reference.startsWith("//")) throw new IOException("M3G external reference");
            if (reference.length() == 0) {
                location = base;
            } else if (reference.charAt(0) == '/') {
                location = resourcePath(percentDecode(reference));
            } else {
                location = resourcePath(resourceDirectory(base) + percentDecode(reference));
            }
            kind = RESOURCE_BASE;
        } else {
            location = resolveUri(base, uri);
            kind = URI_BASE;
        }
        Object3D[] scene = resource(location, kind, loading);
        if (scene.length == 0) throw new IOException("empty M3G reference " + uri);
        return scene[0];
    }

    private Object3D construct(int type, Reader reader) throws IOException {
        switch (type) {
            case 1: return controller(reader);
            case 2: return track(reader);
            case 3: return appearance(reader);
            case 4: return background(reader);
            case 5: return camera(reader);
            case 6: return compositing(reader);
            case 7: return fog(reader);
            case 8: return polygon(reader);
            case 9: return group(reader, new Group());
            case 10: return image2d(reader);
            case 11: return strips(reader);
            case 12: return light(reader);
            case 13: return material(reader);
            case 14:
            case 15:
            case 16: return mesh(reader, type);
            case 17: return texture(reader);
            case 18: return sprite(reader);
            case 19: return keyframes(reader);
            case 20: return vertexArray(reader);
            case 21: return vertexBuffer(reader);
            case 22: return world(reader);
            default: throw new IOException("unsupported M3G object type " + type);
        }
    }

    private static void transformable(Transformable object, Reader reader)
            throws IOException {
        if (reader.bool()) {
            object.setTranslation(reader.scalar(), reader.scalar(), reader.scalar());
            object.setScale(reader.scalar(), reader.scalar(), reader.scalar());
            object.setOrientation(reader.scalar(), reader.scalar(), reader.scalar(),
                                  reader.scalar());
        }
        if (reader.bool()) {
            try {
                object.setTransform(reader.transform());
            } catch (IllegalArgumentException invalid) {
                throw new IOException("M3G transformable matrix");
            }
        }
    }

    private void node(Node object, Reader reader) throws IOException {
        transformable(object, reader);
        object.rendering = reader.bool();
        object.picking = reader.bool();
        object.alpha = reader.byteValue() / 255f;
        object.scope = reader.intValue();
        if (reader.bool()) {
            int zTarget = reader.byteValue();
            int yTarget = reader.byteValue();
            Node zReference = nodeReference(reader);
            Node yReference = nodeReference(reader);
            try {
                object.setAlignment(zReference, zTarget, yReference, yTarget);
            } catch (IllegalArgumentException invalid) {
                throw new IOException("M3G node alignment");
            }
        }
    }

    private Node nodeReference(Reader reader) throws IOException {
        return (Node) optionalReference(reader, Node.class, "M3G alignment reference");
    }

    private AnimationController controller(Reader reader) throws IOException {
        AnimationController controller = new AnimationController();
        float speed = reader.scalar();
        controller.setWeight(reader.scalar());
        controller.setActiveInterval(reader.intValue(), reader.intValue());
        float sequenceTime = reader.scalar();
        int worldTime = reader.intValue();
        controller.setSpeed(speed, worldTime);
        controller.setPosition(sequenceTime, worldTime);
        return controller;
    }

    private AnimationTrack track(Reader reader) throws IOException {
        KeyframeSequence sequence = (KeyframeSequence) requiredReference(
            reader, KeyframeSequence.class, "M3G animation track sequence");
        AnimationController controller = (AnimationController) optionalReference(
            reader, AnimationController.class, "M3G animation track controller");
        try {
            AnimationTrack track = new AnimationTrack(sequence, reader.length());
            track.setController(controller);
            return track;
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G animation track components or property");
        }
    }

    private Appearance appearance(Reader reader) throws IOException {
        Appearance appearance = new Appearance();
        try {
            appearance.setLayer((byte) reader.byteValue());
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G appearance layer");
        }
        appearance.setCompositingMode((CompositingMode) optionalReference(
            reader, CompositingMode.class, "M3G compositing reference"));
        appearance.setFog((Fog) optionalReference(reader, Fog.class, "M3G fog reference"));
        appearance.setPolygonMode((PolygonMode) optionalReference(
            reader, PolygonMode.class, "M3G polygon mode reference"));
        appearance.setMaterial((Material) optionalReference(
            reader, Material.class, "M3G material reference"));
        int count = reader.length();
        if (count > appearance.textures.length) {
            throw new IOException("M3G texture units");
        }
        for (int i = 0; i < count; i++) {
            appearance.setTexture(i, (Texture2D) optionalReference(
                reader, Texture2D.class, "M3G texture reference"));
        }
        return appearance;
    }

    private Background background(Reader reader) throws IOException {
        Background background = new Background();
        background.setColor(reader.rgba());
        try {
            background.setImage((Image2D) optionalReference(
                reader, Image2D.class, "M3G background image format"));
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G background image format");
        }
        try {
            background.setImageMode(reader.byteValue(), reader.byteValue());
            background.setCrop(reader.intValue(), reader.intValue(),
                               reader.intValue(), reader.intValue());
            background.setDepthClearEnable(reader.bool());
            background.setColorClearEnable(reader.bool());
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G background parameters");
        }
        return background;
    }

    private Camera camera(Reader reader) throws IOException {
        Camera camera = new Camera();
        node(camera, reader);
        int mode = reader.byteValue();
        if (mode == Camera.GENERIC) {
            camera.setGeneric(reader.transform());
        } else if (mode == Camera.PERSPECTIVE) {
            camera.setPerspective(reader.scalar(), reader.scalar(),
                                  reader.scalar(), reader.scalar());
        } else if (mode == Camera.PARALLEL) {
            camera.setParallel(reader.scalar(), reader.scalar(),
                               reader.scalar(), reader.scalar());
        } else {
            throw new IOException("M3G projection mode");
        }
        return camera;
    }

    private CompositingMode compositing(Reader reader) throws IOException {
        CompositingMode mode = new CompositingMode();
        try {
            mode.setDepthTestEnable(reader.bool());
            mode.setDepthWriteEnable(reader.bool());
            mode.setColorWriteEnable(reader.bool());
            mode.setAlphaWriteEnable(reader.bool());
            mode.setBlending(reader.byteValue());
            mode.setAlphaThreshold(reader.byteValue() / 255f);
            mode.setDepthOffset(reader.scalar(), reader.scalar());
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G compositing parameters");
        }
        return mode;
    }

    private PolygonMode polygon(Reader reader) throws IOException {
        PolygonMode polygon = new PolygonMode();
        try {
            polygon.setCulling(reader.byteValue());
            polygon.setShading(reader.byteValue());
            polygon.setWinding(reader.byteValue());
            polygon.setTwoSidedLightingEnable(reader.bool());
            polygon.setLocalCameraLightingEnable(reader.bool());
            polygon.setPerspectiveCorrectionEnable(reader.bool());
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G polygon parameters");
        }
        return polygon;
    }

    private Group group(Reader reader, Group group) throws IOException {
        node(group, reader);
        for (int count = reader.length(); count > 0; count--) {
            group.addChild((Node) requiredReference(
                reader, Node.class, "M3G group child"));
        }
        return group;
    }

    private World world(Reader reader) throws IOException {
        World world = (World) group(reader, new World());
        Camera camera = (Camera) optionalReference(
            reader, Camera.class, "M3G active camera");
        // A World without an active camera is the default, valid loaded state,
        // while the public setter rejects null.
        if (camera != null) world.setActiveCamera(camera);
        world.setBackground((Background) optionalReference(
            reader, Background.class, "M3G world background"));
        return world;
    }

    private Light light(Reader reader) throws IOException {
        Light light = new Light();
        node(light, reader);
        float constant = reader.scalar();
        float linear = reader.scalar();
        float quadratic = reader.scalar();
        int color = reader.rgb();
        int mode = reader.byteValue();
        float intensity = reader.scalar();
        float spotAngle = reader.scalar();
        float spotExponent = reader.scalar();
        try {
            light.setAttenuation(constant, linear, quadratic);
            light.setColor(color);
            light.setMode(mode);
            light.setIntensity(intensity);
            light.setSpotAngle(spotAngle);
            light.setSpotExponent(spotExponent);
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G light parameters");
        }
        return light;
    }

    private Material material(Reader reader) throws IOException {
        Material material = new Material();
        try {
            material.setColor(Material.AMBIENT, 0xff000000 | reader.rgb());
            material.setColor(Material.DIFFUSE, reader.rgba());
            material.setColor(Material.EMISSIVE, 0xff000000 | reader.rgb());
            material.setColor(Material.SPECULAR, 0xff000000 | reader.rgb());
            material.setShininess(reader.scalar());
            material.setVertexColorTrackingEnable(reader.bool());
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G material parameters");
        }
        return material;
    }

    private static Fog fog(Reader reader) throws IOException {
        Fog fog = new Fog();
        fog.setColor(reader.rgb());
        try {
            fog.setMode(reader.byteValue());
            if (fog.getMode() == Fog.EXPONENTIAL) {
                fog.setDensity(reader.scalar());
            } else {
                fog.setLinear(reader.scalar(), reader.scalar());
            }
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G fog parameters");
        }
        return fog;
    }

    private Texture2D texture(Reader reader) throws IOException {
        // The transform precedes the image reference, but a projective generic
        // matrix must be decoded into the Texture2D itself, not a temporary Node.
        Reader transforms = transformableData(reader);
        Image2D image = (Image2D) requiredReference(
            reader, Image2D.class, "M3G texture image");
        Texture2D texture;
        try {
            texture = new Texture2D(image);
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G texture dimensions");
        }
        transformable(texture, transforms);
        try {
            texture.setBlendColor(reader.rgb());
            texture.setBlending(reader.byteValue());
            texture.setWrapping(reader.byteValue(), reader.byteValue());
            texture.setFiltering(reader.byteValue(), reader.byteValue());
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G texture parameters");
        }
        return texture;
    }

    // Captures just the Transformable fields: a Boolean followed by the optional
    // component transform (40 bytes) and generic matrix (64 bytes).
    private static Reader transformableData(Reader reader) throws IOException {
        int start = reader.offset;
        if (reader.bool()) reader.skip(40);
        if (reader.bool()) reader.skip(64);
        return new Reader(reader.data, start, reader.offset);
    }

    private Sprite3D sprite(Reader reader) throws IOException {
        Group transform = new Group();
        node(transform, reader);
        Image2D image = (Image2D) requiredReference(
            reader, Image2D.class, "M3G sprite image");
        Appearance appearance = (Appearance) optionalReference(
            reader, Appearance.class, "M3G sprite appearance");
        Sprite3D sprite = new Sprite3D(reader.bool(), image, appearance);
        transform.copyNodeFields(sprite, new Hashtable());
        try {
            sprite.setCrop(reader.intValue(), reader.intValue(), reader.intValue(), reader.intValue());
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G sprite crop");
        }
        return sprite;
    }

    private Image2D image2d(Reader reader) throws IOException {
        int format = reader.byteValue();
        boolean mutable = reader.bool();
        int width = reader.length(), height = reader.length();
        if (format < Image2D.ALPHA || format > Image2D.RGBA) {
            throw new IOException("M3G Image2D format");
        }
        if (width == 0 || height == 0 || (long) width * height > Integer.MAX_VALUE) {
            throw new IOException("M3G Image2D dimensions");
        }
        if (mutable) {
            try {
                return new Image2D(format, width, height);
            } catch (IllegalArgumentException invalid) {
                throw new IOException("M3G Image2D dimensions");
            }
        }
        byte[] palette = reader.byteArray();
        byte[] pixels = reader.byteArray();
        // The public Image2D constructor allows undefined palette entries, but
        // a serialized indexed image must name a defined entry for every pixel.
        if (palette.length != 0) {
            int stride = Image2D.bytesPerPixel(format);
            if (palette.length % stride != 0 || palette.length > 256 * stride) {
                throw new IOException("M3G Image2D data");
            }
            int entries = palette.length / stride;
            if (pixels.length != width * height) {
                throw new IOException("M3G Image2D data");
            }
            for (int i = 0; i < pixels.length; i++) {
                if ((pixels[i] & 255) >= entries) {
                    throw new IOException("M3G object range");
                }
            }
        }
        try {
            return palette.length == 0
                ? new Image2D(format, width, height, pixels)
                : new Image2D(format, width, height, pixels, palette);
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G Image2D data");
        }
    }

    private VertexArray vertexArray(Reader reader) throws IOException {
        int size = reader.byteValue(), components = reader.byteValue();
        int encoding = reader.byteValue(), count = reader.shortValue();
        VertexArray array = new VertexArray(count, components, size);
        if (encoding > 1) {
            throw new IOException("M3G vertex delta encoding");
        }
        int[] previous = new int[components];
        for (int i = 0; i < count; i++) {
            for (int j = 0; j < components; j++) {
                int value = size == 1 ? (byte) reader.byteValue() :
                    (short) reader.shortValue();
                if (encoding == 1) {
                    value += previous[j];
                }
                previous[j] = size == 1 ? (byte) value : (short) value;
                array.data[i * components + j] = (short) previous[j];
            }
        }
        return array;
    }

    private static float scaleBias(Reader reader, float[] bias) throws IOException {
        for (int i = 0; i < bias.length; i++) bias[i] = reader.scalar();
        return reader.scalar();
    }

    private VertexBuffer vertexBuffer(Reader reader) throws IOException {
        VertexBuffer buffer = new VertexBuffer();
        try {
            buffer.setDefaultColor(reader.rgba());
            VertexArray positions = (VertexArray) optionalReference(
                reader, VertexArray.class, "M3G vertex positions");
            float[] bias = new float[3];
            float scale = scaleBias(reader, bias);
            buffer.setPositions(positions, scale, bias);
            buffer.setNormals((VertexArray) optionalReference(
                reader, VertexArray.class, "M3G vertex normals"));
            buffer.setColors((VertexArray) optionalReference(
                reader, VertexArray.class, "M3G vertex colors"));
            int count = reader.length();
            if (count > buffer.texCoords.length) {
                throw new IOException("M3G vertex texture units");
            }
            for (int i = 0; i < count; i++) {
                VertexArray coordinates = (VertexArray) requiredReference(
                    reader, VertexArray.class, "M3G vertex texture coordinates");
                scale = scaleBias(reader, bias);
                buffer.setTexCoords(i, coordinates, scale, bias);
            }
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G vertex buffer parameters");
        }
        return buffer;
    }

    private TriangleStripArray strips(Reader reader) throws IOException {
        int flags = reader.byteValue();
        int format = flags & 127;
        int[] indices = null;
        int base = 0;
        if ((flags & 128) != 0) {
            int count = reader.length();
            if (count > reader.remaining()) {
                throw new IOException("M3G index count");
            }
            indices = new int[count];
            for (int i = 0; i < count; i++) {
                indices[i] = reader.index(format);
            }
        } else {
            base = reader.index(format);
        }
        int[] lengths = reader.indices();
        if (indices == null) {
            int count = 0;
            for (int i = 0; i < lengths.length; i++) {
                if (lengths[i] > 65536 - base - count) {
                    throw new IOException("M3G implicit index count");
                }
                count += lengths[i];
            }
            indices = new int[count];
            for (int i = 0; i < count; i++) {
                indices[i] = base + i;
            }
        }
        return new TriangleStripArray(indices, lengths);
    }

    private Mesh mesh(Reader reader, int type) throws IOException {
        Group transform = new Group();
        node(transform, reader);
        VertexBuffer buffer = (VertexBuffer) requiredReference(
            reader, VertexBuffer.class, "M3G mesh vertex buffer");
        int count = reader.length();
        if (count > reader.remaining() / 8) {
            throw new IOException("M3G submesh count");
        }
        IndexBuffer[] surfaces = new IndexBuffer[count];
        Appearance[] looks = new Appearance[count];
        for (int i = 0; i < count; i++) {
            surfaces[i] = (IndexBuffer) requiredReference(
                reader, IndexBuffer.class, "M3G mesh index buffer");
            looks[i] = (Appearance) optionalReference(
                reader, Appearance.class, "M3G mesh appearance");
        }
        Mesh mesh;
        try {
            if (type == 15) {
                mesh = morphingMesh(reader, buffer, surfaces, looks);
            } else if (type == 16) {
                mesh = skinnedMesh(reader, buffer, surfaces, looks);
            } else {
                mesh = new Mesh(buffer, surfaces, looks);
            }
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G mesh parameters");
        }
        transform.copyNodeFields(mesh, new java.util.Hashtable());
        return mesh;
    }

    private MorphingMesh morphingMesh(Reader reader, VertexBuffer buffer,
                                      IndexBuffer[] surfaces, Appearance[] looks)
            throws IOException {
        int count = reader.length();
        if (count == 0 || count > reader.remaining() / 8 || count * 8 != reader.remaining()) {
            throw new IOException("M3G morph target count");
        }
        VertexBuffer[] targets = new VertexBuffer[count];
        float[] weights = new float[count];
        for (int i = 0; i < count; i++) {
            Object3D target = requiredReference(
                reader, VertexBuffer.class, "M3G morph target reference");
            targets[i] = (VertexBuffer) target;
            weights[i] = reader.scalar();
        }
        try {
            MorphingMesh mesh = new MorphingMesh(buffer, targets, surfaces, looks);
            mesh.setWeights(weights);
            return mesh;
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G morph mesh parameters");
        }
    }

    private SkinnedMesh skinnedMesh(Reader reader, VertexBuffer buffer,
                                    IndexBuffer[] surfaces, Appearance[] looks)
            throws IOException {
        Object3D skeleton = requiredReference(reader, Group.class, "M3G skeleton reference");
        int count = reader.length();
        if (count > reader.remaining() / 16 || count * 16 != reader.remaining()) {
            throw new IOException("M3G bone reference count");
        }
        try {
            SkinnedMesh mesh = new SkinnedMesh(buffer, surfaces, looks, (Group) skeleton);
            for (int i = 0; i < count; i++) {
                Node bone = (Node) requiredReference(
                    reader, Node.class, "M3G bone reference");
                int firstVertex = reader.length();
                int vertexCount = reader.length();
                int weight = reader.intValue();
                mesh.addTransform(bone, weight, firstVertex, vertexCount);
            }
            return mesh;
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G skinning parameters");
        } catch (IndexOutOfBoundsException invalid) {
            throw new IOException("M3G bone vertex range");
        } catch (ArithmeticException invalid) {
            throw new IOException("M3G bone bind transform");
        }
    }

    private KeyframeSequence keyframes(Reader reader) throws IOException {
        int interpolation = reader.byteValue();
        int repeat = reader.byteValue();
        int encoding = reader.byteValue();
        int duration = reader.length();
        int first = reader.length(), last = reader.length();
        int components = reader.length(), frames = reader.length();
        if (encoding > 2 || frames > reader.remaining()) {
            throw new IOException("M3G keyframe format");
        }
        KeyframeSequence sequence;
        try {
            sequence = new KeyframeSequence(frames, components, interpolation);
            // A zero duration is the API default and its validity is deferred
            // until animation time, so a serialized zero stays unset.
            if (duration != 0) sequence.setDuration(duration);
            sequence.setRepeatMode(repeat);
            sequence.setValidRange(first, last);
        } catch (IllegalArgumentException invalid) {
            throw new IOException("M3G keyframe format");
        } catch (IndexOutOfBoundsException invalid) {
            throw new IOException("M3G keyframe range");
        }
        float[] bias = new float[components], scale = new float[components];
        if (encoding != 0) {
            for (int i = 0; i < components; i++) {
                bias[i] = reader.scalar();
            }
            for (int i = 0; i < components; i++) {
                scale[i] = reader.scalar() / (encoding == 1 ? 255 : 65535);
            }
        }
        float[] values = new float[components];
        for (int frame = 0; frame < frames; frame++) {
            int time = reader.length();
            for (int i = 0; i < components; i++) {
                values[i] = encoding == 0 ? reader.scalar() :
                    bias[i] + scale[i] * (encoding == 1 ?
                        reader.byteValue() : reader.shortValue());
            }
            try {
                sequence.setKeyframe(frame, time, values);
            } catch (IllegalArgumentException invalid) {
                throw new IOException("M3G keyframe values");
            }
        }
        return sequence;
    }

    private static final class Chunk {
        final int type;
        final Reader reader;

        Chunk(int type, Reader reader) {
            this.type = type;
            this.reader = reader;
        }
    }

    private static final class Reader {
        final byte[] data;
        final int end;
        int offset;

        Reader(byte[] data, int offset, int end) throws IOException {
            if (offset < 0 || offset > end || end > data.length) {
                throw new IOException("M3G object range");
            }
            this.data = data;
            this.offset = offset;
            this.end = end;
        }

        int remaining() {
            return end - offset;
        }

        void skip(int count) throws IOException {
            if (count < 0 || count > remaining()) {
                throw new IOException("truncated M3G data");
            }
            offset += count;
        }

        Reader slice(int length) throws IOException {
            int start = offset;
            skip(length);
            return new Reader(data, start, offset);
        }

        int byteValue() throws IOException {
            if (offset == end) {
                throw new IOException("truncated M3G data");
            }
            return data[offset++] & 255;
        }

        boolean bool() throws IOException {
            int value = byteValue();
            if (value > 1) throw new IOException("M3G boolean");
            return value == 1;
        }

        int shortValue() throws IOException {
            return byteValue() | byteValue() << 8;
        }

        int intValue() throws IOException {
            return shortValue() | shortValue() << 16;
        }

        int length() throws IOException {
            int value = intValue();
            if (value < 0) {
                throw new IOException("M3G length");
            }
            return value;
        }

        byte[] byteArray() throws IOException {
            int count = length();
            int start = offset;
            skip(count);
            byte[] value = new byte[count];
            System.arraycopy(data, start, value, 0, count);
            return value;
        }

        int index(int format) throws IOException {
            if (format == 0) return length();
            if (format == 1) return byteValue();
            if (format == 2) return shortValue();
            throw new IOException("M3G index format");
        }

        int[] indices() throws IOException {
            int count = length();
            if (count > remaining() / 4) {
                throw new IOException("M3G array length");
            }
            int[] result = new int[count];
            for (int i = 0; i < count; i++) {
                result[i] = length();
            }
            return result;
        }

        float scalar() throws IOException {
            int bits = intValue();
            int exponent = bits & 0x7f800000;
            // The format allows only normal values and positive zero.
            if (exponent == 0x7f800000 || (exponent == 0 && bits != 0)) {
                throw new IOException("M3G float value");
            }
            return Float.intBitsToFloat(bits);
        }

        int rgb() throws IOException {
            return byteValue() << 16 | byteValue() << 8 | byteValue();
        }

        int rgba() throws IOException {
            return rgb() | byteValue() << 24;
        }

        Transform transform() throws IOException {
            float[] array = new float[16];
            for (int i = 0; i < array.length; i++) {
                array[i] = scalar();
            }
            Transform value = new Transform();
            value.set(array);
            return value;
        }

        String string() throws IOException {
            int start = offset;
            while (byteValue() != 0) {
            }
            return new String(data, start, offset - start - 1, "UTF-8");
        }
    }
}
