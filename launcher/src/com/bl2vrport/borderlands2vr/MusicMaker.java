package com.bl2vrport.borderlands2vr;

/** Makes GAME_DIR/launcher-music.ogg on the headset from the player's own game files
 *  (libwemdec.so: the Wwise stream -> vgmstream -> Ogg Vorbis), for installs made by the
 *  launcher's Steam download where no PC made it (tools\make-launcher-music.ps1 does it there). */
final class MusicMaker {
    /** the main menu theme's stream in WillowGame/CookedPCConsole/Audio_Streaming.pck */
    static final long MENU_THEME = 0x519399cL;
    static boolean loaded;

    static native int make(String pck, long offset, String outOgg, String tmpDir);

    /** 0 = made; <0 = failed (the launcher then simply stays quiet) */
    static synchronized int makeMenuTheme(String gameDir, String tmpDir) {
        try {
            if (!loaded) { System.loadLibrary("wemdec"); loaded = true; }
            return make(gameDir + "/WillowGame/CookedPCConsole/Audio_Streaming.pck", MENU_THEME,
                        gameDir + "/launcher-music.ogg", tmpDir);
        } catch (Throwable t) { return -100; }
    }
}
