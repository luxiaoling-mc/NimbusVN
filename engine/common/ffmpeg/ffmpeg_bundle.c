/*
 * Anchor translation unit for the single FFmpeg shared library built on
 * Windows and Android (ffmpeg.dll / libffmpeg.so). The actual code is linked
 * in from the static FFmpeg archives with whole-archive semantics.
 */
int nimbus_ffmpeg_bundle_anchor(void)
{
    return 1;
}
