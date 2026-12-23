// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#include "Language.hpp"

#include <jni.h>

#include <atomic>
#include <cstring>

namespace rs::i18n {
namespace {
std::atomic<int> g_language{static_cast<int>(Language::Chinese)};
}

Language current() {
    return static_cast<Language>(g_language.load(std::memory_order_relaxed));
}

void detect(void *javaVm) {
    auto *vm = reinterpret_cast<JavaVM *>(javaVm);
    if (!vm) return;

    JNIEnv *env = nullptr;
    bool attached = false;
    const jint status = vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6);
    if (status == JNI_EDETACHED) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
        attached = true;
    } else if (status != JNI_OK) {
        return;
    }

    bool chinese = false;
    do {
        jclass localeCls = env->FindClass("java/util/Locale");
        if (!localeCls) break;
        jmethodID getDefault =
            env->GetStaticMethodID(localeCls, "getDefault", "()Ljava/util/Locale;");
        if (!getDefault) break;
        jobject locale = env->CallStaticObjectMethod(localeCls, getDefault);
        if (!locale) break;
        jmethodID getLanguage =
            env->GetMethodID(localeCls, "getLanguage", "()Ljava/lang/String;");
        if (!getLanguage) break;
        auto language = static_cast<jstring>(env->CallObjectMethod(locale, getLanguage));
        if (!language) break;
        const char *chars = env->GetStringUTFChars(language, nullptr);
        if (chars) {
            chinese = std::strncmp(chars, "zh", 2) == 0;
            env->ReleaseStringUTFChars(language, chars);
        }
        env->DeleteLocalRef(language);
        env->DeleteLocalRef(locale);
        env->DeleteLocalRef(localeCls);
    } while (false);

    if (env->ExceptionCheck()) env->ExceptionClear();
    if (attached) vm->DetachCurrentThread();

    g_language.store(static_cast<int>(chinese ? Language::Chinese : Language::English),
                     std::memory_order_relaxed);
}

} // namespace rs::i18n
