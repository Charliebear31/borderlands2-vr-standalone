package com.bl2vrport.borderlands2vr;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

import in.dragonbra.javasteam.types.DepotManifest;

/**
 * Buffered stand-ins for the calls inside JavaSteam's DepotManifest.saveToFile / loadFromFile.
 * build-quest.ps1 (tools\PatchCall.java) points those calls here. Unbuffered, saving one of Steam's file
 * lists to /sdcard made thousands of tiny writes and took minutes; buffered it takes a moment.
 */
public final class ManifestIO {
    public static void serialize(DepotManifest m, OutputStream out) throws IOException {
        BufferedOutputStream b = new BufferedOutputStream(out, 1 << 16);
        m.serialize(b);
        b.flush();                 // saveToFile closes the file itself afterwards
    }
    public static DepotManifest deserialize(DepotManifest.Companion c, InputStream in) {
        return c.deserialize(new BufferedInputStream(in, 1 << 16));
    }
}
