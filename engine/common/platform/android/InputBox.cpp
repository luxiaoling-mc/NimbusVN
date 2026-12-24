// Android JNI input box backend (see platform/InputBox.h).
#include "platform/InputBox.h"

#include <SDL3/SDL_system.h>

#include <jni.h>

#include <string>
#include <vector>

namespace nimbus::platform {

int show_input_box(std::string& text, const std::string& caption, const std::string& prompt,
                   const std::vector<std::string>& buttons) {
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    if (!env) return 1;

    jclass cls = env->FindClass("org/nimbusvn/platform/InputDialog");
    if (!cls) {
        env->ExceptionClear();
        return 1;
    }
    jmethodID showMethod = env->GetStaticMethodID(
        cls, "ShowInputBox",
        "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;)V");
    if (!showMethod) {
        env->ExceptionClear();
        env->DeleteLocalRef(cls);
        return 1;
    }

    std::vector<std::string> labels = buttons;
    if (labels.empty()) labels = {"OK", "Cancel"};
    if (labels.size() == 1) labels.emplace_back("Cancel");

    jstring jTitle = env->NewStringUTF(caption.c_str());
    jstring jPrompt = env->NewStringUTF(prompt.c_str());
    jstring jText = env->NewStringUTF(text.c_str());

    jclass strCls = env->FindClass("java/lang/String");
    jobjectArray jButtons = env->NewObjectArray(static_cast<jsize>(labels.size()), strCls, nullptr);
    for (size_t i = 0; i < labels.size(); ++i) {
        jstring jBtn = env->NewStringUTF(labels[i].c_str());
        env->SetObjectArrayElement(jButtons, static_cast<jsize>(i), jBtn);
        env->DeleteLocalRef(jBtn);
    }
    env->DeleteLocalRef(strCls);

    env->CallStaticVoidMethod(cls, showMethod, jTitle, jPrompt, jText, jButtons);
    env->DeleteLocalRef(jTitle);
    env->DeleteLocalRef(jPrompt);
    env->DeleteLocalRef(jText);
    env->DeleteLocalRef(jButtons);

    jmethodID waitMethod = env->GetStaticMethodID(cls, "WaitInputResult", "()I");
    if (!waitMethod) {
        env->ExceptionClear();
        env->DeleteLocalRef(cls);
        return 1;
    }
    jint resultCode = env->CallStaticIntMethod(cls, waitMethod);

    if (resultCode == 0) {
        jmethodID getResultMethod =
            env->GetStaticMethodID(cls, "GetInputResult", "()Ljava/lang/String;");
        if (getResultMethod) {
            jstring jResult =
                static_cast<jstring>(env->CallStaticObjectMethod(cls, getResultMethod));
            if (jResult) {
                const char* utf8 = env->GetStringUTFChars(jResult, nullptr);
                if (utf8) {
                    text = utf8;
                    env->ReleaseStringUTFChars(jResult, utf8);
                }
                env->DeleteLocalRef(jResult);
            }
        }
    }

    env->DeleteLocalRef(cls);
    return resultCode == 0 ? 0 : 1;
}

bool input_query(const std::string& title, const std::string& prompt, std::string& value) {
    return show_input_box(value, title, prompt, {"OK", "Cancel"}) == 0;
}

} // namespace nimbus::platform
