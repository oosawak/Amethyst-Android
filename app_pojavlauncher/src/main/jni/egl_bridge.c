#include <jni.h>
#include <assert.h>
#include <dlfcn.h>
#include <elf.h>
#include <android/log.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
#include <unistd.h>

#include <EGL/egl.h>
#include <GL/osmesa.h>
#include "ctxbridges/osmesa_loader.h"
#include <androidnsbypass/nsbypass_t.h>
#include <androidnsbypass/nsbypass.h>
#ifdef GLES_TEST
#include <GLES2/gl2.h>
#endif

#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <android/rect.h>
#include <string.h>
#include <environ/environ.h>
#include <android/dlext.h>
#include "utils.h"
#include "ctxbridges/bridge_tbl.h"
#include "ctxbridges/osm_bridge.h"

#define GLFW_CLIENT_API 0x22001
/* Consider GLFW_NO_API as Vulkan API */
#define GLFW_NO_API 0
#define GLFW_OPENGL_API 0x30001

// This means that the function is an external API and that it will be used
#define EXTERNAL_API __attribute__((used))
// This means that you are forced to have this function/variable for ABI compatibility
#define ABI_COMPAT __attribute__((unused))


struct PotatoBridge {

    /* EGLContext */ void* eglContext;
    /* EGLDisplay */ void* eglDisplay;
    /* EGLSurface */ void* eglSurface;
/*
    void* eglSurfaceRead;
    void* eglSurfaceDraw;
*/
};
EGLConfig config;
struct PotatoBridge potatoBridge;

#include "ctxbridges/egl_loader.h"
#include "ctxbridges/osmesa_loader.h"

#define RENDERER_GL4ES 1
#define RENDERER_VK_ZINK 2
#define RENDERER_VULKAN 4

EXTERNAL_API void pojavTerminate() {
    printf("EGLBridge: Terminating\n");

    switch (pojav_environ->config_renderer) {
        case RENDERER_GL4ES: {
            eglMakeCurrent_p(potatoBridge.eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            eglDestroySurface_p(potatoBridge.eglDisplay, potatoBridge.eglSurface);
            eglDestroyContext_p(potatoBridge.eglDisplay, potatoBridge.eglContext);
            eglTerminate_p(potatoBridge.eglDisplay);
            eglReleaseThread_p();

            potatoBridge.eglContext = EGL_NO_CONTEXT;
            potatoBridge.eglDisplay = EGL_NO_DISPLAY;
            potatoBridge.eglSurface = EGL_NO_SURFACE;
        } break;

            //case RENDERER_VIRGL:
        case RENDERER_VK_ZINK: {
            // Nothing to do here
        } break;
    }
}

JNIEXPORT void JNICALL Java_net_kdt_pojavlaunch_utils_JREUtils_setupBridgeWindow(JNIEnv* env, ABI_COMPAT jclass clazz, jobject surface) {
    pojav_environ->pojavWindow = ANativeWindow_fromSurface(env, surface);
    if(br_setup_window != NULL) br_setup_window();
}


JNIEXPORT void JNICALL
Java_net_kdt_pojavlaunch_utils_JREUtils_releaseBridgeWindow(ABI_COMPAT JNIEnv *env, ABI_COMPAT jclass clazz) {
    ANativeWindow_release(pojav_environ->pojavWindow);
}

EXTERNAL_API void* pojavGetCurrentContext() {
    return br_get_current();
}

static void *g_vulkan_ptr = NULL;
static struct android_namespace_t* vulkanLoaderNs;

// Report the function that the Android 10 Vulkan loader will actually call.
// dlsym(handle, ...) is insufficient here: it walks the loader's dependencies,
// while this inspects the already-relocated PLT slot used by libvulkan.so.
static void log_vulkan_dlopen_binding(void *loader_handle, void *loader_entry) {
#if defined(__aarch64__)
    Dl_info loader_info = {0};
    if (!dladdr(loader_entry, &loader_info) || loader_info.dli_fbase == NULL) {
        __android_log_print(ANDROID_LOG_WARN, "AmethystVulkan",
                            "Cannot locate Vulkan loader image for PLT inspection");
        return;
    }

    const Elf64_Ehdr *ehdr = (const Elf64_Ehdr *) loader_info.dli_fbase;
    if (ehdr->e_ident[EI_CLASS] != ELFCLASS64 || ehdr->e_phentsize != sizeof(Elf64_Phdr)) {
        __android_log_print(ANDROID_LOG_WARN, "AmethystVulkan",
                            "Unexpected Vulkan loader ELF header");
        return;
    }

    const Elf64_Phdr *phdrs = (const Elf64_Phdr *)
            ((const uint8_t *) ehdr + ehdr->e_phoff);
    const Elf64_Dyn *dynamic = NULL;
    for (Elf64_Half i = 0; i < ehdr->e_phnum; ++i) {
        if (phdrs[i].p_type == PT_DYNAMIC) {
            dynamic = (const Elf64_Dyn *) ((const uint8_t *) ehdr + phdrs[i].p_vaddr);
            break;
        }
    }
    if (dynamic == NULL) {
        __android_log_print(ANDROID_LOG_WARN, "AmethystVulkan",
                            "Vulkan loader has no PT_DYNAMIC segment");
        return;
    }

    const Elf64_Sym *symtab = NULL;
    const char *strtab = NULL;
    const Elf64_Rela *rela = NULL;
    size_t rela_size = 0;
    for (const Elf64_Dyn *d = dynamic; d->d_tag != DT_NULL; ++d) {
        switch (d->d_tag) {
            case DT_SYMTAB: symtab = (const Elf64_Sym *) ((const uint8_t *) ehdr + d->d_un.d_ptr); break;
            case DT_STRTAB: strtab = (const char *) ehdr + d->d_un.d_ptr; break;
            case DT_JMPREL: rela = (const Elf64_Rela *) ((const uint8_t *) ehdr + d->d_un.d_ptr); break;
            case DT_PLTRELSZ: rela_size = d->d_un.d_val; break;
            default: break;
        }
    }
    if (symtab == NULL || strtab == NULL || rela == NULL || rela_size % sizeof(Elf64_Rela) != 0) {
        __android_log_print(ANDROID_LOG_WARN, "AmethystVulkan",
                            "Vulkan loader PLT relocation metadata is incomplete");
        return;
    }

    for (size_t i = 0; i < rela_size / sizeof(Elf64_Rela); ++i) {
        size_t sym_index = ELF64_R_SYM(rela[i].r_info);
        const char *name = strtab + symtab[sym_index].st_name;
        if (strcmp(name, "android_dlopen_ext") != 0) continue;

        void *target = *(void **) ((uint8_t *) ehdr + rela[i].r_offset);
        Dl_info target_info = {0};
        dladdr(target, &target_info);
        __android_log_print(ANDROID_LOG_INFO, "AmethystVulkan",
                            "libvulkan android_dlopen_ext JUMP_SLOT=%p provider=%s handle=%p",
                            target,
                            target_info.dli_fname ? target_info.dli_fname : "<unknown>",
                            loader_handle);
        return;
    }
    __android_log_print(ANDROID_LOG_WARN, "AmethystVulkan",
                        "Vulkan loader has no android_dlopen_ext PLT relocation");
#else
    (void) loader_handle;
    (void) loader_entry;
    __android_log_print(ANDROID_LOG_WARN, "AmethystVulkan",
                        "Vulkan PLT provider inspection is currently implemented for arm64");
#endif
}

void* load_turnip_vulkan() {
    if(getenv("POJAV_LOAD_TURNIP") == NULL) return NULL;
    if(g_vulkan_ptr) return g_vulkan_ptr;

    __android_log_print(ANDROID_LOG_INFO, "AmethystVulkan", "Turnip requested; native dir=%s", getenv("POJAV_NATIVEDIR"));

    const char* native_dir = getenv("POJAV_NATIVEDIR");
    const char* cache_dir = getenv("TMPDIR");
    vulkanLoaderNs = private_create_namespace(
            "vulkan-loader-NS",
            NULL,
            NULL,
            ANDROID_NAMESPACE_TYPE_SHARED_ISOLATED,
            NULL,
            NULL,
            __builtin_return_address(0)
            );
    // The hook has libandroidnsbypass.so as a DT_NEEDED dependency. Make the
    // namespace link available before loading it, otherwise the isolated
    // namespace cannot resolve the hook's dependencies.
    if (!private_link_namespaces_all_libs(vulkanLoaderNs, get_escape_namespace())) {
        __android_log_print(ANDROID_LOG_ERROR, "AmethystVulkan",
                            "Failed to link Vulkan loader namespace to system libraries");
        return NULL;
    }
    void *hook_handle = linker_ns_dlopen("liblinkerhook.so", RTLD_GLOBAL | RTLD_NOW, vulkanLoaderNs);
    if (hook_handle == NULL) {
        __android_log_print(ANDROID_LOG_ERROR, "AmethystVulkan",
                            "Failed to load liblinkerhook.so: %s", dlerror());
        return NULL;
    }
    __android_log_print(ANDROID_LOG_INFO, "AmethystVulkan",
                        "Loaded liblinkerhook.so handle=%p", hook_handle);
    #if defined(__aarch64__) || defined(__x86_64__)
    #define VULKAN_LOADER_PATH "/system/lib64/libvulkan.so"
    #elif defined(__arm__) || defined(__i386__)
    #define VULKAN_LOADER_PATH "/system/lib/libvulkan.so"
    #endif
    void *handle = linker_ns_dlopen_unique(
            VULKAN_LOADER_PATH,
            cache_dir,
            RTLD_LOCAL | RTLD_NOW,
            vulkanLoaderNs);
    void *entry = handle ? dlsym(handle, "vkGetInstanceProcAddr") : NULL;
    Dl_info entry_info = {0};
    dladdr(entry, &entry_info);
    if (handle != NULL) log_vulkan_dlopen_binding(handle, entry);
    __android_log_print(ANDROID_LOG_INFO, "AmethystVulkan",
                        "Turnip unique loader handle=%p gipa=%p image=%s",
                        handle, entry, entry_info.dli_fname ? entry_info.dli_fname : "<unknown>");
    return handle;
}

static void set_vulkan_ptr(void* ptr) {
    char envval[64];
    sprintf(envval, "%"PRIxPTR, (uintptr_t)ptr);
    g_vulkan_ptr = ptr;
    setenv("VULKAN_PTR", envval, 1);
}

void load_vulkan() {
    if(android_get_device_api_level() >= 28) { // the loader does not support below that
#ifdef ADRENO_POSSIBLE
        void* result = load_turnip_vulkan();
        if(result != NULL) {
            printf("AdrenoSupp: Loaded Turnip, loader address: %p\n", result);
            set_vulkan_ptr(result);
            return;
        }
#endif
    }
    printf("OSMDroid: loading vulkan regularly...\n");
    void* vulkan_ptr = dlopen("libvulkan.so", RTLD_LAZY | RTLD_LOCAL);
    printf("OSMDroid: loaded vulkan, ptr=%p\n", vulkan_ptr);
    set_vulkan_ptr(vulkan_ptr);
}

int pojavInitOpenGL() {
    // Only affects GL4ES as of now
    const char *forceVsync = getenv("FORCE_VSYNC");
    if (strcmp(forceVsync, "true") == 0)
        pojav_environ->force_vsync = true;

    // NOTE: Override for now.
    const char *renderer = getenv("AMETHYST_RENDERER");
    if (strncmp("opengles", renderer, 8) == 0) {
        pojav_environ->config_renderer = RENDERER_GL4ES;
        if (!strcmp(renderer, "opengles3_desktopgl_zink_kopper")) {
            load_vulkan();
            setenv("GALLIUM_DRIVER", "zink", 1);
            setenv("MESA_ANDROID_NO_KMS_SWRAST", "1", 1);
            setenv("MESA_LOADER_DRIVER_OVERRIDE", "zink", true);
        }
        set_gl_bridge_tbl();
    } else if (strcmp(renderer, "vulkan_zink") == 0) {
        pojav_environ->config_renderer = RENDERER_VK_ZINK;
        load_vulkan();
        setenv("GALLIUM_DRIVER","zink",1);
        set_osm_bridge_tbl();
    } else printf("EGLBridge: Renderer was not configured as a bridge. Consider adding \"opengles\" to the start of renderer name if it crashes");
    if(br_init()) {
        br_setup_window();
    }
    return 0;
}

extern void updateMonitorSize(int width, int height);

EXTERNAL_API int pojavInit() {
    pojav_environ->glfwThreadVmEnv = get_attached_env(pojav_environ->runtimeJavaVMPtr);
    if(pojav_environ->glfwThreadVmEnv == NULL) {
        printf("Failed to attach Java-side JNIEnv to GLFW thread\n");
        return 0;
    }
    ANativeWindow_acquire(pojav_environ->pojavWindow);
    pojav_environ->savedWidth = ANativeWindow_getWidth(pojav_environ->pojavWindow);
    pojav_environ->savedHeight = ANativeWindow_getHeight(pojav_environ->pojavWindow);
    ANativeWindow_setBuffersGeometry(pojav_environ->pojavWindow,pojav_environ->savedWidth,pojav_environ->savedHeight,AHARDWAREBUFFER_FORMAT_R8G8B8X8_UNORM);
    updateMonitorSize(pojav_environ->savedWidth, pojav_environ->savedHeight);
    pojavInitOpenGL();
    return 1;
}

EXTERNAL_API void pojavSetWindowHint(int hint, int value) {
    if (hint != GLFW_CLIENT_API) return;
    switch (value) {
        case GLFW_NO_API:
            pojav_environ->config_renderer = RENDERER_VULKAN;
            /* Nothing to do: initialization is handled in Java-side */
            // pojavInitVulkan();
            break;
        case GLFW_OPENGL_API: {
            const char *renderer = getenv("AMETHYST_RENDERER");
            if (strncmp(renderer, "opengles", 8) == 0) {
                pojav_environ->config_renderer = RENDERER_GL4ES;
            } else if (strcmp(renderer, "vulkan_zink") == 0) {
                pojav_environ->config_renderer = RENDERER_VK_ZINK;
            }
            /* Nothing to do: initialization is called in pojavCreateContext */
            // pojavInitOpenGL();
            break;
        }
        default:
            printf("GLFW: Unimplemented API 0x%x\n", value);
            abort();
    }
}

EXTERNAL_API void pojavSwapBuffers() {
    br_swap_buffers();
}


EXTERNAL_API void pojavMakeCurrent(void* window) {
    br_make_current((basic_render_window_t*)window);
}

EXTERNAL_API void* pojavCreateContext(void* contextSrc) {
    if (pojav_environ->config_renderer == RENDERER_VULKAN) {
        return (void *) pojav_environ->pojavWindow;
    }
    return br_init_context((basic_render_window_t*)contextSrc);
}

void* maybe_load_vulkan() {
    // We use the env var because
    // 1. it's easier to do that
    // 2. it won't break if something will try to load vulkan and osmesa simultaneously
    if(getenv("VULKAN_PTR") == NULL) load_vulkan();
    return (void*) strtoul(getenv("VULKAN_PTR"), NULL, 0x10);
}

EXTERNAL_API JNIEXPORT jlong JNICALL
Java_org_lwjgl_vulkan_VK_getVulkanDriverHandle(ABI_COMPAT JNIEnv *env, ABI_COMPAT jclass thiz) {
    printf("EGLBridge: LWJGL-side Vulkan loader requested the Vulkan handle\n");
    return (jlong) maybe_load_vulkan();
}

EXTERNAL_API void pojavSwapInterval(int interval) {
    br_swap_interval(interval);
}

