package org.nitrokart3d.recomp;

import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.FileVisitResult;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.SimpleFileVisitor;
import java.nio.file.StandardCopyOption;
import java.nio.file.attribute.BasicFileAttributes;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Enumeration;
import java.util.Arrays;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.UUID;
import java.util.regex.Pattern;
import java.util.zip.CRC32;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

final class GraphicsPackStore {
    static final String MANIFEST = "pack.manifest";
    static final long MAX_ARCHIVE = 512L << 20;
    private static final long MAX_TOTAL = 768L << 20;
    private static final long MAX_ATC_TOTAL = 256L << 20;
    private static final long MAX_ATC_ENTRY = 24L << 20;
    private static final long MAX_ENTRY = 64L << 20;
    private static final long RESERVE = 32L << 20;
    private static final int MAX_ENTRIES = 1024;
    private static final int MAX_MANIFEST = 192 << 10;
    private static final int MAX_UNIFIED_ENTRIES = 1280;
    private static final int MAX_UNIFIED_MANIFEST = 264 << 10;
    private static final long MAX_UNIFIED_TOTAL = 912L << 20;
    private static final String REMOVED = "removed";
    private static final Pattern SHA = Pattern.compile("[0-9a-f]{64}");
    private static final Pattern GENERATION = Pattern.compile("[0-9a-f-]{36}");
    private static final Pattern NAME = Pattern.compile("[\\p{L}\\p{N} ._()+-]{1,80}");
    private static final Pattern VERSION = Pattern.compile("[0-9][A-Za-z0-9.-]{0,30}");
    private static final Pattern DOCUMENT = Pattern.compile("(?:CREDITS|LICENSE|NOTICE)(?:-[A-Za-z0-9._-]+)?\\.(?:txt|md|json)");
    private static final Pattern HD_ASSET = Pattern.compile(
            "hd-(?:world|course-art)/(?:[a-z0-9_-]+/)?[0-9a-f-]{1,96}\\.hd03"
            + "|hd-registry/(?:registry\\.bin|[a-f0-9]{64}\\.(?:nrv|rgba|ktx))"
            + "|hd/effects-atlas\\.(?:rgba|ktx)"
            + "|hd-atc/[0-9a-f]{64}\\.ktx");
    private static final Pattern MODEL_ASSET = Pattern.compile(
            "hd-models/[0-9a-f]{64}(?:\\.[0-9a-f]{64}\\.[lr])?(?:\\.l[234])?"
            + "\\.(?:nrm|nrv|nrs|rgba|nrt|nre|nrb|nsh)"
            + "|hd-models/[0-9a-f]{64}\\.(?:atci|atcr)"
            + "|hd-atc/[0-9a-f]{64}\\.ktx"
            + "|hd-effects/shield(?:\\.hd03|\\.nrv|-wave\\.glb|-spawn\\.psn|-(?:spawn|active|impact|disappear|break)\\.mp3)");
    private static final byte[] HEX = "0123456789abcdef".getBytes(StandardCharsets.US_ASCII);

    enum Slot {
        HD("hd"), MODELS("models"), UNIFIED("unified");

        final String id;

        Slot(String id) {
            this.id = id;
        }
    }

    static final class Installed {
        final File directory;
        final String name;
        final String version;

        Installed(File directory, String name, String version) {
            this.directory = directory;
            this.name = name;
            this.version = version;
        }
    }

    private static final class Member {
        final long size;
        final String sha;
        final String reference;

        Member(long size, String sha, String reference) {
            this.size = size;
            this.sha = sha;
            this.reference = reference;
        }
    }

    private static final class Manifest {
        final String name;
        final String version;
        final Map<String, Member> members = new LinkedHashMap<>();
        long size;
        int zipMembers;

        Manifest(String name, String version) {
            this.name = name;
            this.version = version;
        }
    }

    private final Path root;
    private final String ipaSha;

    GraphicsPackStore(File files, String ipaSha) {
        this.root = files.toPath().resolve("graphics-packs");
        this.ipaSha = ipaSha;
    }

    Installed active(Slot slot) {
        try {
            return readActive(slot);
        } catch (IOException failure) {
            return null;
        }
    }

    private boolean unifiedSelected() {
        return !Files.notExists(root.resolve(Slot.UNIFIED.id).resolve("active"));
    }

    Installed activeForLaunch(boolean models) {
        if (unifiedSelected()) return active(Slot.UNIFIED);
        return active(models ? Slot.MODELS : Slot.HD);
    }

    boolean hasLegacyInstallation() {
        return !unifiedSelected() && (active(Slot.HD) != null || active(Slot.MODELS) != null);
    }

    private Installed readActive(Slot slot) throws IOException {
        Path parent = root.resolve(slot.id);
        Path pointer = parent.resolve("active");
        if (Files.notExists(pointer)) return null;
        if (!Files.isRegularFile(pointer) || Files.size(pointer) > 512)
            throw new IOException("Installation actuelle illisible.");
        String contents = new String(Files.readAllBytes(pointer), StandardCharsets.UTF_8);
        if (slot == Slot.UNIFIED && contents.equals(REMOVED)) return null;
        String[] fields = contents.split("\t", -1);
        if (fields.length != 3 || !GENERATION.matcher(fields[0]).matches()
                || !NAME.matcher(fields[1]).matches() || !VERSION.matcher(fields[2]).matches())
            throw new IOException("Installation actuelle illisible.");
        Path directory = parent.resolve(fields[0]).resolve("files");
        if (!Files.isDirectory(directory)) throw new IOException("Dossier du pack actuel manquant.");
        return new Installed(directory.toFile(), fields[1], fields[2]);
    }

    // Archive and extraction streams are bounded independently. Reading the central directory
    // also rejects an interrupted ZIP before any temporary payload is written.
    private static void checkDirectory(File archive, int maxEntries) throws IOException {
        try (RandomAccessFile input = new RandomAccessFile(archive, "r")) {
            long length = input.length();
            if (length < 22 || length > MAX_ARCHIVE) throw new IOException("Taille du ZIP hors limites.");
            int endSize = (int) Math.min(length, 22 + 65535L);
            byte[] end = new byte[endSize];
            input.seek(length - endSize);
            input.readFully(end);
            for (int i = endSize - 22; i >= 0; --i) {
                if (u32(end, i) != 0x06054b50L || i + 22 + u16(end, i + 20) != endSize) continue;
                int entries = u16(end, i + 10);
                long centralSize = u32(end, i + 12);
                long centralStart = u32(end, i + 16);
                if (u16(end, i + 4) != 0 || u16(end, i + 6) != 0
                        || entries != u16(end, i + 8) || entries < 2 || entries > maxEntries + 1
                        || centralSize < 46L * entries || centralSize > (1 << 20)
                        || centralStart + centralSize != length - endSize + i)
                    throw new IOException("Répertoire ZIP incompatible.");
                input.seek(centralStart);
                byte[] central = new byte[(int) centralSize];
                input.readFully(central);
                int offset = 0;
                for (int entry = 0; entry < entries; ++entry) {
                    if (offset > central.length - 46 || u32(central, offset) != 0x02014b50L)
                        throw new IOException("Répertoire ZIP invalide.");
                    int mode = u16(central, offset + 40) & 0170000;
                    if ((central[offset + 5] & 255) == 3 && mode != 0 && mode != 0100000)
                        throw new IOException("Lien ou fichier spécial interdit dans le ZIP.");
                    if ((u16(central, offset + 8) & 1) != 0 || u16(central, offset + 34) != 0)
                        throw new IOException("Archive chiffrée ou fractionnée.");
                    offset += 46 + u16(central, offset + 28) + u16(central, offset + 30)
                            + u16(central, offset + 32);
                }
                if (offset != central.length) throw new IOException("Répertoire ZIP incomplet.");
                return;
            }
            throw new IOException("ZIP incomplet ou invalide.");
        }
    }

    private static int u16(byte[] bytes, int offset) {
        return (bytes[offset] & 255) | ((bytes[offset + 1] & 255) << 8);
    }

    private static long u32(byte[] bytes, int offset) {
        return u16(bytes, offset) | ((long) u16(bytes, offset + 2) << 16);
    }

    private static boolean validPayload(Slot slot, String path) {
        if (!path.startsWith("files/")) return false;
        String relative = path.substring(6);
        return (slot != Slot.MODELS && HD_ASSET.matcher(relative).matches())
                || (slot != Slot.HD && MODEL_ASSET.matcher(relative).matches());
    }

    private Manifest readManifest(ZipFile zip, Slot slot) throws IOException {
        ZipEntry entry = zip.getEntry(MANIFEST);
        boolean unified = slot == Slot.UNIFIED;
        int maxEntries = unified ? MAX_UNIFIED_ENTRIES : MAX_ENTRIES;
        if (entry == null || entry.getSize() <= 0 || entry.getSize() > (unified ? MAX_UNIFIED_MANIFEST : MAX_MANIFEST))
            throw new IOException("Manifeste du pack manquant ou invalide.");
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        try (InputStream input = zip.getInputStream(entry)) {
            transfer(input, bytes, entry.getSize(), entry.getCrc(), null, new byte[8192]);
        }
        String[] lines = new String(bytes.toByteArray(), StandardCharsets.UTF_8).split("\n", -1);
        String[] header = lines[0].split("\t", -1);
        if (header.length != 6 || !header[0].equals("nitrokart-pack") || !header[1].equals(unified ? "2" : "1")
                || !header[2].equals(slot.id) || !header[3].equals(ipaSha))
            throw new IOException("Type ou version de jeu incompatible.");
        if (!NAME.matcher(header[4]).matches() || !VERSION.matcher(header[5]).matches()
                || lines.length > maxEntries + 2 || !lines[lines.length - 1].isEmpty())
            throw new IOException("Identité du pack invalide.");
        Manifest manifest = new Manifest(header[4], header[5]);
        Set<String> folded = new HashSet<>();
        long atcBytes = 0;
        long ordinaryBytes = 0;
        boolean hasPayload = false;
        for (int i = 1; i < lines.length - 1; i++) {
            String[] fields = lines[i].split("\t", -1);
            if ((fields.length != 3 && (!unified || fields.length != 4))
                    || !SHA.matcher(fields[0]).matches() || !fields[1].matches("[1-9][0-9]{0,8}"))
                throw new IOException("Ligne de manifeste invalide.");
            long size = Long.parseLong(fields[1]);
            String path = fields[2];
            boolean payload = validPayload(slot, path);
            if (!payload && !DOCUMENT.matcher(path).matches()) throw new IOException("Ressource interdite dans ce pack.");
            if (!folded.add(path.toLowerCase(Locale.ROOT))) throw new IOException("Ressource en double.");
            String reference = fields.length == 4 ? fields[3] : null;
            if (reference != null) {
                Member original = manifest.members.get(reference);
                if (!payload || !validPayload(slot, reference) || original == null || original.reference != null
                        || original.size != size || !original.sha.equals(fields[0])
                        || !path.substring(path.lastIndexOf('.')).equals(reference.substring(reference.lastIndexOf('.'))))
                    throw new IOException("Référence de ressource invalide.");
            } else {
                ++manifest.zipMembers;
            }
            boolean atc = payload && (path.endsWith(".atci") || path.endsWith(".atcr") || path.endsWith(".ktx"));
            if (atc) {
                if (size > MAX_ATC_ENTRY || size > MAX_ATC_TOTAL - atcBytes)
                    throw new IOException("Taille décompressée ATC hors limites.");
                atcBytes += size;
            } else {
                long totalLimit = unified ? MAX_UNIFIED_TOTAL : MAX_TOTAL;
                if (size > (payload ? MAX_ENTRY : MAX_MANIFEST) || size > totalLimit - ordinaryBytes)
                    throw new IOException("Taille décompressée hors limites.");
                ordinaryBytes += size;
            }
            manifest.members.put(path, new Member(size, fields[0], reference));
            manifest.size += size;
            hasPayload |= payload;
        }
        if (!hasPayload) throw new IOException("Le pack ne contient aucune ressource graphique.");
        return manifest;
    }

    private static void checkMembers(ZipFile zip, Manifest manifest) throws IOException {
        Set<String> seen = new HashSet<>();
        Enumeration<? extends ZipEntry> entries = zip.entries();
        while (entries.hasMoreElements()) {
            ZipEntry zipEntry = entries.nextElement();
            String name = zipEntry.getName();
            if (!seen.add(name) || zipEntry.isDirectory()) throw new IOException("Entrée ZIP en double ou invalide.");
            if (name.equals(MANIFEST)) continue;
            Member declaration = manifest.members.get(name);
            if (declaration == null || declaration.reference != null || zipEntry.getSize() != declaration.size)
                throw new IOException("Le contenu du ZIP diffère du manifeste.");
        }
        if (seen.size() != manifest.zipMembers + 1) throw new IOException("Ressource déclarée manquante.");
    }

    private static void transfer(InputStream input, java.io.OutputStream output, long expectedSize,
                                 long expectedCrc, String expectedSha, byte[] buffer) throws IOException {
        MessageDigest digest = null;
        if (expectedSha != null) {
            try {
                digest = MessageDigest.getInstance("SHA-256");
            } catch (NoSuchAlgorithmException impossible) {
                throw new AssertionError(impossible);
            }
        }
        CRC32 crc = new CRC32();
        long remaining = expectedSize;
        for (int n; (n = input.read(buffer)) != -1; ) {
            if (n > remaining) throw new IOException("Une ressource dépasse la taille déclarée.");
            remaining -= n;
            crc.update(buffer, 0, n);
            if (digest != null) digest.update(buffer, 0, n);
            output.write(buffer, 0, n);
        }
        if (remaining != 0 || crc.getValue() != expectedCrc
                || (digest != null && !expectedSha.equals(hex(digest.digest()))))
            throw new IOException("Taille ou empreinte du pack incorrecte.");
    }

    private static String hex(byte[] bytes) {
        byte[] text = new byte[2 * bytes.length];
        for (int i = 0; i < bytes.length; ++i) {
            text[2 * i] = HEX[(bytes[i] & 255) >>> 4];
            text[2 * i + 1] = HEX[bytes[i] & 15];
        }
        return new String(text, StandardCharsets.US_ASCII);
    }

    interface Progress {
        void onMember(int done, int total);
    }

    Installed install(File archive, Slot slot) throws IOException {
        return install(archive, slot, null);
    }

    Installed install(File archive, Slot slot, Progress progress) throws IOException {
        checkDirectory(archive, slot == Slot.UNIFIED ? MAX_UNIFIED_ENTRIES : MAX_ENTRIES);
        Path parent = root.resolve(slot.id);
        Files.createDirectories(parent);
        cleanInactive(parent, readActive(slot));
        try (ZipFile zip = new ZipFile(archive, StandardCharsets.UTF_8)) {
            Manifest manifest = readManifest(zip, slot);
            checkMembers(zip, manifest);
            if (parent.toFile().getUsableSpace() < manifest.size + RESERVE)
                throw new IOException("Espace libre insuffisant pour conserver le pack actuel pendant la mise à jour.");
            String id = UUID.randomUUID().toString();
            Path staging = Files.createDirectory(parent.resolve(id));
            boolean committed = false;
            try {
                byte[] buffer = new byte[64 * 1024];
                int completed = 0;
                if (progress != null) progress.onMember(completed, manifest.members.size());
                for (Map.Entry<String, Member> row : manifest.members.entrySet()) {
                    String name = row.getKey();
                    Member declaration = row.getValue();
                    Path target = staging.resolve(name);
                    Files.createDirectories(target.getParent());
                    if (declaration.reference != null) {
                        linkOrCopy(target, staging.resolve(declaration.reference));
                    } else {
                        ZipEntry entry = zip.getEntry(name);
                        try (InputStream from = zip.getInputStream(entry);
                             FileOutputStream to = new FileOutputStream(target.toFile())) {
                            transfer(from, to, declaration.size, entry.getCrc(), declaration.sha, buffer);
                            to.getFD().sync();
                        }
                    }
                    ++completed;
                    if (progress != null && (completed % 8 == 0 || completed == manifest.members.size()))
                        progress.onMember(completed, manifest.members.size());
                }
                publish(parent, id + "\t" + manifest.name + "\t" + manifest.version);
                committed = true;
            } finally {
                if (!committed) deleteTreeQuietly(staging);
            }
            Installed installed = new Installed(staging.resolve("files").toFile(), manifest.name, manifest.version);
            cleanInactive(parent, installed);
            return installed;
        }
    }

    Installed migrateLegacy() throws IOException {
        if (unifiedSelected()) return readActive(Slot.UNIFIED);
        Installed hd = readActive(Slot.HD), models = readActive(Slot.MODELS);
        if (hd == null && models == null) return null;
        Path parent = Files.createDirectories(root.resolve(Slot.UNIFIED.id));
        cleanInactive(parent, null);
        String id = UUID.randomUUID().toString();
        Path staging = Files.createDirectory(parent.resolve(id));
        Path files = Files.createDirectory(staging.resolve("files"));
        String title = hd != null && models != null ? "Nitro Kart 3D HD (migré)" : (hd != null ? hd.name : models.name);
        String version = hd != null && models != null ? "2.0-migration" : (hd != null ? hd.version : models.version);
        boolean committed = false;
        try {
            if (hd != null) migrateFiles(hd.directory.toPath(), files, Slot.HD);
            if (models != null) migrateFiles(models.directory.toPath(), files, Slot.MODELS);
            publish(parent, id + "\t" + title + "\t" + version);
            committed = true;
            return new Installed(files.toFile(), title, version);
        } finally {
            if (!committed) deleteTreeQuietly(staging);
        }
    }

    private static void migrateFiles(Path source, Path target, Slot slot) throws IOException {
        Files.walkFileTree(source, new SimpleFileVisitor<Path>() {
            @Override public FileVisitResult visitFile(Path file, BasicFileAttributes attributes) throws IOException {
                Path relative = source.relativize(file);
                if (!attributes.isRegularFile() || !validPayload(slot, "files/" + relative.toString().replace('\\', '/')))
                    throw new IOException("Installation ancienne illisible.");
                Path destination = target.resolve(relative);
                if (Files.exists(destination)) {
                    if (!sameBytes(file, destination))
                        throw new IOException("Les anciens packs contiennent des ressources incompatibles.");
                } else {
                    Files.createDirectories(destination.getParent());
                    linkOrCopy(destination, file);
                }
                return FileVisitResult.CONTINUE;
            }
        });
    }

    private static boolean sameBytes(Path first, Path second) throws IOException {
        long remaining = Files.size(first);
        if (remaining != Files.size(second)) return false;
        byte[] a = new byte[65536], b = new byte[a.length];
        try (DataInputStream left = new DataInputStream(Files.newInputStream(first));
             DataInputStream right = new DataInputStream(Files.newInputStream(second))) {
            while (remaining != 0) {
                int count = (int) Math.min(remaining, a.length);
                left.readFully(a, 0, count);
                right.readFully(b, 0, count);
                if (!Arrays.equals(a, b)) return false;
                remaining -= count;
            }
        }
        return true;
    }

    private static void linkOrCopy(Path destination, Path source) throws IOException {
        try {
            Files.createLink(destination, source);
        } catch (IOException | UnsupportedOperationException failure) {
            Files.copy(source, destination);
            try (RandomAccessFile copy = new RandomAccessFile(destination.toFile(), "rw")) {
                copy.getFD().sync();
            }
        }
    }

    private static void publish(Path parent, String contents) throws IOException {
        Path pointer = Files.createTempFile(parent, "active-", ".tmp");
        try {
            try (FileOutputStream to = new FileOutputStream(pointer.toFile())) {
                to.write(contents.getBytes(StandardCharsets.UTF_8));
                to.getFD().sync();
            }
            Files.move(pointer, parent.resolve("active"), StandardCopyOption.ATOMIC_MOVE,
                       StandardCopyOption.REPLACE_EXISTING);
        } finally {
            try { Files.deleteIfExists(pointer); } catch (IOException ignored) { }
        }
    }

    void removePack() throws IOException {
        Path parent = Files.createDirectories(root.resolve(Slot.UNIFIED.id));
        publish(parent, REMOVED);
        cleanInactive(parent, null);
        remove(Slot.HD);
        remove(Slot.MODELS);
    }

    void remove(Slot slot) throws IOException {
        Path parent = root.resolve(slot.id);
        Files.deleteIfExists(parent.resolve("active"));
        cleanInactive(parent, null);
    }

    private static void cleanInactive(Path parent, Installed installed) {
        Path keep = installed == null ? null : installed.directory.toPath().getParent();
        try (java.nio.file.DirectoryStream<Path> children = Files.newDirectoryStream(parent)) {
            for (Path path : children) {
                String name = path.getFileName().toString();
                if (!path.equals(keep) && (GENERATION.matcher(name).matches() || name.startsWith("active-")))
                    deleteTreeQuietly(path);
            }
        } catch (IOException | java.nio.file.DirectoryIteratorException ignored) { }
    }

    private static void deleteTreeQuietly(Path path) {
        try {
            Files.walkFileTree(path, new SimpleFileVisitor<Path>() {
                @Override public FileVisitResult visitFile(Path file, BasicFileAttributes attributes) throws IOException {
                    Files.delete(file);
                    return FileVisitResult.CONTINUE;
                }

                @Override public FileVisitResult postVisitDirectory(Path directory, IOException failure) throws IOException {
                    if (failure != null) throw failure;
                    Files.delete(directory);
                    return FileVisitResult.CONTINUE;
                }
            });
        } catch (IOException ignored) { }
    }
}
