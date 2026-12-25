#ifndef RAPIDLINK_RUNTIME_SDK_C_H
#define RAPIDLINK_RUNTIME_SDK_C_H

#include "../../include/runtime-sdk.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#ifdef __cplusplus
extern "C"
{
#endif

    typedef int32_t runtime_sdk_status_t;
    enum
    {
        RUNTIME_SDK_OK = 0,
        RUNTIME_SDK_INVALID_ARGUMENT = 1,
        RUNTIME_SDK_INVALID_STATE = 2,
        RUNTIME_SDK_ABI_MISMATCH = 3
    };

    typedef struct runtime_sdk_api
    {
        uint32_t(RUNTIME_SDK_CALL *runtime_abi_version)(void);
        uint32_t(RUNTIME_SDK_CALL *runtime_envelope_version)(void);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_init)(void);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_init_ex)(const runtime_init_options_t *options);
        void(RUNTIME_SDK_CALL *runtime_destroy)(void);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_poll)(void);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_run)(void);
        void(RUNTIME_SDK_CALL *runtime_stop)(void);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_is_in_sync_wait)(void);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_set_host_type)(const char *hostType);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_set_domain)(const char *domain);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_set_host_data)(const uint8_t *data, uint32_t dataLen);
        int32_t(RUNTIME_SDK_CALL *runtime_get_bound_port)(void);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_list_hosts)(runtime_host_info_t **outHosts, uint32_t *outCount);
        uint32_t(RUNTIME_SDK_CALL *runtime_on)(const runtime_callbacks_t *callbacks);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_off)(uint32_t listenerId);
        uint32_t(RUNTIME_SDK_CALL *runtime_event_count)(uint32_t flag);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_event_envelopes)(uint32_t flag, runtime_event_item_t **outItems, uint32_t *outCount);
        uint64_t(RUNTIME_SDK_CALL *runtime_next_task_id)(void);
        uint64_t(RUNTIME_SDK_CALL *runtime_task)(const runtime_task_options_t *options);
        uint64_t(RUNTIME_SDK_CALL *runtime_stream)(const runtime_stream_options_t *options);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_reply)(const runtime_reply_options_t *options);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_cancel)(const runtime_cancel_options_t *options);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_async_task)(const runtime_task_options_t *options, const runtime_task_callback_t *callback, void *userData);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_async_stream)(const runtime_stream_options_t *options, const runtime_stream_callback_t *callback, void *userData);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_sync_task)(const runtime_task_options_t *options, runtime_envelope_t **outReply);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_sync_stream)(const runtime_stream_options_t *options, runtime_envelope_t **outReply);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_event)(const runtime_event_options_t *options);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_async_event)(const runtime_event_options_t *options, const runtime_event_callback_t *callback, void *userData);
        runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_sync_event)(const runtime_event_options_t *options, runtime_envelope_t **outReply);
        void(RUNTIME_SDK_CALL *runtime_free)(const void *ptr);
    } runtime_sdk_api_t;

    typedef struct runtime_sdk_library
    {
        void *module;
        runtime_sdk_api_t api;
    } runtime_sdk_library_t;

    static void runtime_sdk_close(runtime_sdk_library_t *library)
    {
        if (library == NULL)
        {
            return;
        }
        if (library->module != NULL)
        {
#if defined(_WIN32)
            FreeLibrary((HMODULE)library->module);
#else
            dlclose(library->module);
#endif
        }
        memset(library, 0, sizeof(*library));
    }

    static runtime_sdk_bool_t runtime_sdk_is_loaded(const runtime_sdk_library_t *library)
    {
        return library != NULL && library->module != NULL ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
    }

    static runtime_sdk_status_t runtime_sdk_open(runtime_sdk_library_t *library, const char *path)
    {
        struct runtime_sdk_binding
        {
            const char *name;
            size_t offset;
            size_t size;
        };
        static const struct runtime_sdk_binding bindings[] = {
            {"runtime_abi_version", offsetof(runtime_sdk_api_t, runtime_abi_version), sizeof(((runtime_sdk_api_t *)NULL)->runtime_abi_version)},
            {"runtime_envelope_version", offsetof(runtime_sdk_api_t, runtime_envelope_version), sizeof(((runtime_sdk_api_t *)NULL)->runtime_envelope_version)},
            {"runtime_init", offsetof(runtime_sdk_api_t, runtime_init), sizeof(((runtime_sdk_api_t *)NULL)->runtime_init)},
            {"runtime_init_ex", offsetof(runtime_sdk_api_t, runtime_init_ex), sizeof(((runtime_sdk_api_t *)NULL)->runtime_init_ex)},
            {"runtime_destroy", offsetof(runtime_sdk_api_t, runtime_destroy), sizeof(((runtime_sdk_api_t *)NULL)->runtime_destroy)},
            {"runtime_poll", offsetof(runtime_sdk_api_t, runtime_poll), sizeof(((runtime_sdk_api_t *)NULL)->runtime_poll)},
            {"runtime_run", offsetof(runtime_sdk_api_t, runtime_run), sizeof(((runtime_sdk_api_t *)NULL)->runtime_run)},
            {"runtime_stop", offsetof(runtime_sdk_api_t, runtime_stop), sizeof(((runtime_sdk_api_t *)NULL)->runtime_stop)},
            {"runtime_is_in_sync_wait", offsetof(runtime_sdk_api_t, runtime_is_in_sync_wait), sizeof(((runtime_sdk_api_t *)NULL)->runtime_is_in_sync_wait)},
            {"runtime_set_host_type", offsetof(runtime_sdk_api_t, runtime_set_host_type), sizeof(((runtime_sdk_api_t *)NULL)->runtime_set_host_type)},
            {"runtime_set_domain", offsetof(runtime_sdk_api_t, runtime_set_domain), sizeof(((runtime_sdk_api_t *)NULL)->runtime_set_domain)},
            {"runtime_set_host_data", offsetof(runtime_sdk_api_t, runtime_set_host_data), sizeof(((runtime_sdk_api_t *)NULL)->runtime_set_host_data)},
            {"runtime_get_bound_port", offsetof(runtime_sdk_api_t, runtime_get_bound_port), sizeof(((runtime_sdk_api_t *)NULL)->runtime_get_bound_port)},
            {"runtime_list_hosts", offsetof(runtime_sdk_api_t, runtime_list_hosts), sizeof(((runtime_sdk_api_t *)NULL)->runtime_list_hosts)},
            {"runtime_on", offsetof(runtime_sdk_api_t, runtime_on), sizeof(((runtime_sdk_api_t *)NULL)->runtime_on)},
            {"runtime_off", offsetof(runtime_sdk_api_t, runtime_off), sizeof(((runtime_sdk_api_t *)NULL)->runtime_off)},
            {"runtime_event_count", offsetof(runtime_sdk_api_t, runtime_event_count), sizeof(((runtime_sdk_api_t *)NULL)->runtime_event_count)},
            {"runtime_event_envelopes", offsetof(runtime_sdk_api_t, runtime_event_envelopes), sizeof(((runtime_sdk_api_t *)NULL)->runtime_event_envelopes)},
            {"runtime_next_task_id", offsetof(runtime_sdk_api_t, runtime_next_task_id), sizeof(((runtime_sdk_api_t *)NULL)->runtime_next_task_id)},
            {"runtime_task", offsetof(runtime_sdk_api_t, runtime_task), sizeof(((runtime_sdk_api_t *)NULL)->runtime_task)},
            {"runtime_stream", offsetof(runtime_sdk_api_t, runtime_stream), sizeof(((runtime_sdk_api_t *)NULL)->runtime_stream)},
            {"runtime_reply", offsetof(runtime_sdk_api_t, runtime_reply), sizeof(((runtime_sdk_api_t *)NULL)->runtime_reply)},
            {"runtime_cancel", offsetof(runtime_sdk_api_t, runtime_cancel), sizeof(((runtime_sdk_api_t *)NULL)->runtime_cancel)},
            {"runtime_async_task", offsetof(runtime_sdk_api_t, runtime_async_task), sizeof(((runtime_sdk_api_t *)NULL)->runtime_async_task)},
            {"runtime_async_stream", offsetof(runtime_sdk_api_t, runtime_async_stream), sizeof(((runtime_sdk_api_t *)NULL)->runtime_async_stream)},
            {"runtime_sync_task", offsetof(runtime_sdk_api_t, runtime_sync_task), sizeof(((runtime_sdk_api_t *)NULL)->runtime_sync_task)},
            {"runtime_sync_stream", offsetof(runtime_sdk_api_t, runtime_sync_stream), sizeof(((runtime_sdk_api_t *)NULL)->runtime_sync_stream)},
            {"runtime_event", offsetof(runtime_sdk_api_t, runtime_event), sizeof(((runtime_sdk_api_t *)NULL)->runtime_event)},
            {"runtime_async_event", offsetof(runtime_sdk_api_t, runtime_async_event), sizeof(((runtime_sdk_api_t *)NULL)->runtime_async_event)},
            {"runtime_sync_event", offsetof(runtime_sdk_api_t, runtime_sync_event), sizeof(((runtime_sdk_api_t *)NULL)->runtime_sync_event)},
            {"runtime_free", offsetof(runtime_sdk_api_t, runtime_free), sizeof(((runtime_sdk_api_t *)NULL)->runtime_free)},
        };
        size_t i;
        void *module = NULL;

        if (library == NULL || path == NULL)
        {
            return RUNTIME_SDK_INVALID_ARGUMENT;
        }
        if (runtime_sdk_is_loaded(library))
        {
            return RUNTIME_SDK_INVALID_STATE;
        }
        memset(library, 0, sizeof(*library));

#if defined(_WIN32)
        {
            int required = MultiByteToWideChar(CP_UTF8, 0, path, -1, 0, 0);
            wchar_t *wide = NULL;
            if (required <= 0)
            {
                return RUNTIME_SDK_INVALID_STATE;
            }
            wide = (wchar_t *)malloc((size_t)required * sizeof(wchar_t));
            if (wide == NULL)
            {
                return RUNTIME_SDK_INVALID_STATE;
            }
            if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, required) <= 0)
            {
                free(wide);
                return RUNTIME_SDK_INVALID_STATE;
            }
            module = (void *)LoadLibraryW(wide);
            free(wide);
        }
#else
        module = dlopen(path, RTLD_NOW | RTLD_LOCAL);
#endif
        if (module == NULL)
        {
            return RUNTIME_SDK_INVALID_STATE;
        }

        for (i = 0; i < sizeof(bindings) / sizeof(bindings[0]); ++i)
        {
            void *symbol = NULL;
#if defined(_WIN32)
            symbol = (void *)GetProcAddress((HMODULE)module, bindings[i].name);
#else
            symbol = dlsym(module, bindings[i].name);
#endif
            if (symbol == NULL || bindings[i].size != sizeof(symbol))
            {
                break;
            }
            memcpy((unsigned char *)&library->api + bindings[i].offset, &symbol, sizeof(symbol));
        }

        if (i != sizeof(bindings) / sizeof(bindings[0]))
        {
#if defined(_WIN32)
            FreeLibrary((HMODULE)module);
#else
            dlclose(module);
#endif
            memset(library, 0, sizeof(*library));
            return RUNTIME_SDK_INVALID_STATE;
        }

        if (library->api.runtime_abi_version() != RUNTIME_SDK_ABI_VERSION)
        {
#if defined(_WIN32)
            FreeLibrary((HMODULE)module);
#else
            dlclose(module);
#endif
            memset(library, 0, sizeof(*library));
            return RUNTIME_SDK_ABI_MISMATCH;
        }

        library->module = module;
        return RUNTIME_SDK_OK;
    }

#ifdef __cplusplus
}
#endif

#endif
