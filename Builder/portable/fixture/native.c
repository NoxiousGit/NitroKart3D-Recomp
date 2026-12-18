#include <jni.h>

JNIEXPORT jint JNICALL Java_org_nitrobuilder_portablefixture_MainActivity_score(
    JNIEnv *env, jclass activity, jint input) {
    (void)env;
    (void)activity;
    return (jint)((unsigned int)input * 3u + 4u);
}
