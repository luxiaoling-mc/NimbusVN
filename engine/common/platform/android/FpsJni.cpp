// Android JNI bridge for the optional FPS overlay (org.nimbusvn.perf.FpsOverlay).
#include "platform/PlatformHost.h"

#include <jni.h>

extern "C" JNIEXPORT void JNICALL
Java_org_nimbusvn_perf_FpsOverlay_nativeSetEnabled(JNIEnv*, jclass, jboolean enabled) {
    nimbus::platform::host_perf_set_enabled(enabled == JNI_TRUE);
}

extern "C" JNIEXPORT jdoubleArray JNICALL
Java_org_nimbusvn_perf_FpsOverlay_nativeGetStats(JNIEnv* env, jclass) {
    const nimbus::platform::HostPerfStats s = nimbus::platform::host_get_perf_stats();
    const jdouble values[6] = {
        s.fps, s.frame_ms, s.min_ms, s.max_ms, s.work_ms, s.work_max_ms,
    };
    jdoubleArray out = env->NewDoubleArray(6);
    if (out) env->SetDoubleArrayRegion(out, 0, 6, values);
    return out;
}
