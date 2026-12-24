#include "tjsCommHead.h"
#include "Platform.h"
#include "PlatformFile.h"
#include "WindowManager.h"
#include "tjsNativeMenuItem.h"

#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>

#include <SDL3/SDL_system.h>
#include <SDL3/SDL_events.h>

//---------------------------------------------------------------------------
static AAssetManager* mgr = NULL;
extern "C" JNIEXPORT void JNICALL Java_org_tvp_krkr_KRKRActivity_setNativeAssetManager(
    JNIEnv* env, jobject instance, jobject assetManager)
{
    mgr = AAssetManager_fromJava(env, assetManager);
}
tTVPMemoryStream* GetResourceStream(const ttstr& filename)
{
    AAsset* assetFile = AAssetManager_open(mgr, filename.AsStdString().c_str(), AASSET_MODE_BUFFER);
    if (assetFile)
    {
        size_t fileLength = AAsset_getLength(assetFile);
        tTVPMemoryStream* ret = new tTVPMemoryStream(nullptr, fileLength);
        AAsset_read(assetFile, ret->GetInternalBuffer(), fileLength);
        AAsset_close(assetFile);
        return ret;
    }
    return nullptr;
}
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
static tTJSNI_MenuItem *sdl_current_menu = NULL;
#define SDL_EVENT_MENU_CLICK (SDL_EVENT_USER + 1)
#define SDL_EVENT_TYPE_QUIT SDL_EVENT_QUIT
extern "C" JNIEXPORT void JNICALL
Java_org_tvp_krkr_KRKRCall_nativeOnMenuItemClick(JNIEnv* env, jclass clazz, jint itemId, jstring itemCaption)
{
    if(!sdl_current_menu || itemId >= sdl_current_menu->GetChildren().size()) return;
    tTJSNI_MenuItem* subitm = static_cast<tTJSNI_MenuItem*>(sdl_current_menu->GetChildren().at(itemId));
    SDL_Event event;
    SDL_zero(event);
    event.type = SDL_EVENT_MENU_CLICK;
    event.user.data1 = subitm;
    SDL_PushEvent(&event);
}

extern "C" JNIEXPORT void JNICALL
Java_org_tvp_krkr_KRKRCall_nativeOnMenuDismiss(JNIEnv* env, jclass clazz)
{
    SDL_Event event;
    SDL_zero(event);
    event.type = SDL_EVENT_MENU_CLICK;
    event.user.data1 = NULL;
    SDL_PushEvent(&event);
}

void TVPInvokeMenu(int x, int y, void* _menu)
{
    // 获取菜单们
    if(_menu) sdl_current_menu = static_cast<tTJSNI_MenuItem*>(_menu);
    else
    {
        iTJSDispatch2 *menuobj = TVPGetMenuDispatch(TVPGetActiveWindow());
        if (!menuobj) return;
        menuobj->NativeInstanceSupport(TJS_NIS_GETINSTANCE,
                                        tTJSNC_MenuItem::ClassID, (iTJSNativeInstance**)&sdl_current_menu);
        if (sdl_current_menu->GetChildren().empty()) return;
    }
    JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();

    // 构建java数据
    int count = sdl_current_menu->GetChildren().size();
    jclass dataClass = env->FindClass("org/tvp/krkr/KRKRCall$MenuItemData");
    jmethodID constructor = env->GetMethodID(dataClass, "<init>", "(ILjava/lang/String;)V");
    jobjectArray itemArray = env->NewObjectArray(count, dataClass, NULL);
    for (int i = 0; i < count; i++) {
        tTJSNI_MenuItem *subitem = static_cast<tTJSNI_MenuItem*>(sdl_current_menu->GetChildren().at(i));
        ttstr captions; subitem->GetCaption(captions);
        if (captions.IsEmpty() || captions == TJS_N("+")) continue;
        jstring caption = env->NewStringUTF(captions.c_str());
        jobject jitem = env->NewObject(dataClass, constructor, i, caption);
        jfieldID typeField = env->GetFieldID(dataClass, "type", "Lorg/tvp/krkr/KRKRCall$MenuItemType;");
        jclass typeClass = env->FindClass("org/tvp/krkr/KRKRCall$MenuItemType");
        jfieldID typeValue = NULL;
        if(!subitem->GetChildren().empty())
            typeValue = env->GetStaticFieldID(typeClass, "SUBMENU", "Lorg/tvp/krkr/KRKRCall$MenuItemType;");
        else if(subitem->GetGroup() > 0 || subitem->GetRadio())
            typeValue = env->GetStaticFieldID(typeClass, "NORMAL", "Lorg/tvp/krkr/KRKRCall$MenuItemType;");
        else if(subitem->GetChecked())
            typeValue = env->GetStaticFieldID(typeClass, "CHECKBOX", "Lorg/tvp/krkr/KRKRCall$MenuItemType;");
        else if(captions == "-")
            typeValue = env->GetStaticFieldID(typeClass, "SEPARATOR", "Lorg/tvp/krkr/KRKRCall$MenuItemType;");
        else
            typeValue = env->GetStaticFieldID(typeClass, "NORMAL", "Lorg/tvp/krkr/KRKRCall$MenuItemType;");
        jobject typeObj = env->GetStaticObjectField(typeClass, typeValue);
        env->SetObjectField(jitem, typeField, typeObj);
        jfieldID checkedField = env->GetFieldID(dataClass, "checked", "Z");
        env->SetBooleanField(jitem, checkedField, subitem->GetChecked());
        env->SetObjectArrayElement(itemArray, i, jitem);
        env->DeleteLocalRef(caption);
        env->DeleteLocalRef(jitem);
    }

    // 调用系统显示
    jclass cls = env->FindClass("org/tvp/krkr/KRKRCall");
    jmethodID method = env->GetStaticMethodID(cls, "showDynamicMenu", "(II[Lorg/tvp/krkr/KRKRCall$MenuItemData;)V");
    env->CallStaticVoidMethod(cls, method, x, y, itemArray);
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(dataClass);
    env->DeleteLocalRef(itemArray);

    // 内部事件循环，阻塞等待菜单点击或关闭
    SDL_Event event;
    while (true)
    {
        if (SDL_WaitEventTimeout(&event, 100) == 0)
            continue;

        if (event.type == SDL_EVENT_MENU_CLICK)
        {
            if (event.user.data1)
            {
                tTJSNI_MenuItem* subitm = static_cast<tTJSNI_MenuItem*>(event.user.data1);
                if (!subitm->GetChildren().empty())
                    TVPInvokeMenu(0, 0, subitm);
                else
                    subitm->OnClick();
            }
            break;
        }
        if (event.type == SDL_EVENT_TYPE_QUIT)
        {
            break;
        }
        SDL_PushEvent(&event);
    }
}
//---------------------------------------------------------------------------