/*
 * RHI selection and dispatch.
 *
 * The 'tyrquake_renderer' core option selects a backend at
 * retro_load_game time.  Today only two values are valid:
 *
 *   auto      -> Future: try the frontend's preferred HW
 *                context via GET_PREFERRED_HW_RENDER, then a
 *                fallback chain (vulkan -> d3d12 -> d3d11 ->
 *                gl -> software).  Phase 1 has only the
 *                software backend built, so auto always
 *                lands there.
 *   software  -> Always the software backend, regardless of
 *                what the frontend offers.  Useful for
 *                debugging or when the user wants the SW
 *                rasterizer's specific look (per-span affine
 *                texturing, palette + colormap output) even
 *                though the frontend's video driver could
 *                support a HW path.
 *
 * The option is marked requires-restart in
 * libretro_core_options.h so any change tears down and
 * rebuilds at game-load.  No hot-swap.
 */

#include "rhi.h"
#include "common.h"
#include "zone.h"
#include <string.h>
#include <libretro.h>

const render_backend_t *g_rhi = NULL;

/* User preference (Phase 5 scaffolding) for the 3D-
 * rendering path on backends that support compute
 * shaders.  Default is `true` (Quake-on-compute, SW-look
 * via GPU) -- the libretro layer overwrites this from
 * the `tyrquake_compute_rendering` core option at
 * startup / update.  Read by individual backends in
 * their init / draw_view paths; backends without
 * compute support simply ignore it.
 *
 * Note: this is a *preference*, not a capability flag.
 * Future code that wants to know whether the active
 * backend actually honors the request should query the
 * backend rather than read this directly (no such
 * query exists yet -- the scaffolding lands the
 * preference; capability reporting comes when the
 * second compute-capable backend lands and there's
 * something to disambiguate). */
qboolean g_rhi_compute_rendering = false;

/* environ_cb / log_cb are owned by libretro.c.  Same extern
 * pattern menu.c uses for environ_cb.  log_cb is the
 * libretro frontend's logger; using it (rather than
 * Con_Printf) routes init-time messages to whatever the
 * frontend captures -- typically a log window or stdout --
 * instead of burying them in Quake's in-game console
 * scrollback. */
extern retro_environment_t environ_cb;
extern retro_log_printf_t  log_cb;

/* The Vulkan backend for the user's compute preference: the compute
 * port of the software rasteriser, or the hardware rasteriser. */
static const render_backend_t *
rhi_vulkan_backend(void)
{
    return g_rhi_compute_rendering ? &g_rhi_backend_vk : &g_rhi_backend_hw_vk;
}

/* Whether the build has the device a backend draws with. */
static qboolean
rhi_compiled_in(const render_backend_t *b)
{
    if (b == &g_rhi_backend_vk || b == &g_rhi_backend_hw_vk)
#ifdef RHI_HAVE_VULKAN
        return true;
#else
        return false;
#endif
    if (b == &g_rhi_backend_hw_gl)
#ifdef RHI_HAVE_OPENGL
        return true;
#else
        return false;
#endif
    if (b == &g_rhi_backend_hw_d3d9)
#ifdef RHI_HAVE_D3D9
        return true;
#else
        return false;
#endif
    if (b == &g_rhi_backend_hw_d3d11)
#ifdef RHI_HAVE_D3D11
        return true;
#else
        return false;
#endif
    if (b == &g_rhi_backend_hw_d3d12)
#ifdef RHI_HAVE_D3D12
        return true;
#else
        return false;
#endif
    if (b == &g_rhi_backend_hw_deko3d)
#ifdef RHI_HAVE_DEKO3D
        return true;
#else
        return false;
#endif
    if (b == &g_rhi_backend_hw_metal)
#ifdef RHI_HAVE_METAL
        return true;
#else
        return false;
#endif
    return true;
}

static const render_backend_t *
rhi_pick_backend(void)
{
    struct retro_variable var;
    const char *value = NULL;
    unsigned preferred = RETRO_HW_CONTEXT_NONE;

    var.key   = "tyrquake_renderer";
    var.value = NULL;
    if (environ_cb && environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var))
        value = var.value;

    /* Explicit selection.  A backend whose init() fails (the build has
     * no such backend, or the frontend has no such context) falls back
     * to software in rhi_init. */
    if (value && strcmp(value, "software") == 0)
        return &g_rhi_backend_sw;
    if (value && strcmp(value, "vulkan") == 0)
        return rhi_vulkan_backend();
    if (value && strcmp(value, "d3d9") == 0)
        return &g_rhi_backend_hw_d3d9;
    if (value && strcmp(value, "d3d11") == 0)
        return &g_rhi_backend_hw_d3d11;
    if (value && strcmp(value, "d3d12") == 0)
        return &g_rhi_backend_hw_d3d12;
    if (value && strcmp(value, "deko3d") == 0)
        return &g_rhi_backend_hw_deko3d;
    if (value && strcmp(value, "metal") == 0)
        return &g_rhi_backend_hw_metal;
    if (value && strcmp(value, "opengl") == 0)
        return &g_rhi_backend_hw_gl;

    /* Auto: the context type of the frontend's video driver. */
    if (environ_cb)
        environ_cb(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &preferred);
    if (log_cb)
        log_cb(RETRO_LOG_INFO,
               "rhi: renderer on auto, the frontend prefers context type %u\n",
               preferred);
    switch (preferred)
    {
        case RETRO_HW_CONTEXT_D3D9:
            return &g_rhi_backend_hw_d3d9;
        case RETRO_HW_CONTEXT_D3D11:
            return &g_rhi_backend_hw_d3d11;
        case RETRO_HW_CONTEXT_D3D12:
            return &g_rhi_backend_hw_d3d12;
        case RETRO_HW_CONTEXT_DEKO3D:
            return &g_rhi_backend_hw_deko3d;
        case RETRO_HW_CONTEXT_METAL:
            return &g_rhi_backend_hw_metal;
        case RETRO_HW_CONTEXT_OPENGL:
        case RETRO_HW_CONTEXT_OPENGL_CORE:
            return &g_rhi_backend_hw_gl;
        default:
            break;
    }
    return rhi_vulkan_backend();
}

qboolean
rhi_init(void)
{
    const render_backend_t *candidate;

    if (g_rhi)
        return true;  /* already up; idempotent */

    /* First try the preferred candidate (explicit user
     * selection or the head of the auto chain).  On init
     * failure, fall back to the software backend, which is
     * always available and whose init() is trivially
     * successful.  This keeps 'auto' robust: the user always
     * gets *some* renderer.
     *
     * The fallback step is unconditional rather than driven
     * by the option value: if the user explicitly asked for
     * 'vulkan' but the build flag is off (or the HW context
     * handshake fails), we still want a playable game.  The
     * log line documents which backend actually came up so
     * the user can see the fallback happened. */
    /* Which build this is and what it can draw with, so that a log
     * says for itself what was tried. */
    if (log_cb)
        log_cb(RETRO_LOG_INFO,
               "rhi: selection built " __DATE__ " " __TIME__ "; devices:"
#ifdef RHI_HAVE_VULKAN
               " vulkan"
#endif
#ifdef RHI_HAVE_OPENGL
               " opengl"
#endif
#ifdef RHI_HAVE_D3D9
               " direct3d9"
#endif
#ifdef RHI_HAVE_D3D11
               " direct3d11"
#endif
#ifdef RHI_HAVE_D3D12
               " direct3d12"
#endif
#ifdef RHI_HAVE_DEKO3D
               " deko3d"
#endif
#ifdef RHI_HAVE_METAL
               " metal"
#endif
               " software; compute rendering %s\n",
               g_rhi_compute_rendering ? "on" : "off");

    candidate = rhi_pick_backend();
    if (candidate && candidate->init && candidate->init()) {
        g_rhi = candidate;
        /* Phase 5b-06 follow-up: route Cache_Free / Cache_Move
         * notifications into the backend's pointer-cache
         * invalidator (Vulkan overlay slot cache, etc.).  NULL
         * for backends with no GPU-side pointer cache (SW). */
        Cache_SetInvalidateCallback(g_rhi->notify_cache_invalidate);
        if (log_cb)
            log_cb(RETRO_LOG_INFO, "rhi: %s backend active\n", g_rhi->name);
        return true;
    }

    if (candidate && candidate != &g_rhi_backend_sw) {
        if (log_cb)
            log_cb(RETRO_LOG_WARN,
                   "rhi: %s backend init failed (%s); falling back to software\n",
                   candidate->name ? candidate->name : "(unnamed)",
                   rhi_compiled_in(candidate)
                   ? "the frontend refused the context: its video driver "
                     "must be the same kind unless it may switch drivers"
                   : "not compiled into this build");
    }

    if (g_rhi_backend_sw.init && g_rhi_backend_sw.init()) {
        g_rhi = &g_rhi_backend_sw;
        Cache_SetInvalidateCallback(g_rhi->notify_cache_invalidate);
        if (log_cb)
            log_cb(RETRO_LOG_INFO, "rhi: software backend active\n");
        return true;
    }

    if (log_cb)
        log_cb(RETRO_LOG_ERROR, "rhi: no backend stood up\n");
    return false;
}

void
rhi_shutdown(void)
{
    const render_backend_t *active = g_rhi;
    if (!active)
        return;
    /* Clear g_rhi before the backend tears down so concurrent
     * callers (there shouldn't be any in the libretro
     * single-threaded model, but be conservative) don't
     * dispatch into a half-destroyed backend.
     *
     * Phase 5b-06 follow-up: drop the cache invalidate callback
     * first so any Cache_Free that runs during teardown (host
     * shutdown unwinds models, sound, etc.) doesn't trampoline
     * into a backend that's mid-destroy. */
    Cache_SetInvalidateCallback(NULL);
    g_rhi = NULL;
    if (active->shutdown)
        active->shutdown();
}
