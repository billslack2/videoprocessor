/*
 * VideoProcessor source plugin interface: a DLL in plugins/sources/ beside
 * VideoProcessor.exe, shown as one more capture input.
 *
 * Plain C with fixed-width fields, so any compiler agrees on the layout; no
 * C++ types, exceptions or CRT objects cross it, and memory is freed by
 * whoever allocated it.
 *
 * Versions: VP asks vp_source_plugin_get_api for VP_SOURCE_PLUGIN_ABI_VERSION
 * first, then each older one down to VP_SOURCE_PLUGIN_ABI_VERSION_OLDEST, and
 * refuses a table whose abi_version is not the one answered or whose
 * struct_size is smaller than VP's. A newer version only adds. The host,
 * state and frame carry VP's struct_size, so a field may be added at their
 * end without a new version: use only the fields it covers; VP zeroes what it
 * hands over to fill.
 *
 * Threads: create, start, stop, get_state and send_command on VP's GUI
 * thread; wait_frame on one reader thread, between start and stop;
 * release_frame, clock_now, frames_* and host->log on any thread. VP may hold
 * several frames and release them in any order, even after stop; destroy
 * comes once, on any thread, after the last release.
 * host->wait_presented on the plugin's own threads only: from send_command or
 * wait_frame it would wait on its own thread.
 *
 * Timestamps are on the plugin's clock, in clock_ticks_per_second ticks.
 *
 * Frames: one block, planes tightly packed, no row padding but R10L's.
 *   P010: Y plane, then interleaved CbCr at half height; 16-bit
 *         little-endian words, 10 bits in the high bits, limited range.
 *   R10L: one 32-bit little-endian word per pixel, R in bits 31-22, G 21-12,
 *         B 11-2, 1-0 zero; limited range; rows of ((width + 63) / 64) * 256
 *         bytes, padding ignored.
 *   BGRA8: bytes B, G, R, A, as an HDMI RGB capture delivers them. A TV-led
 *         Dolby Vision picture goes this way, declared SDR Rec.709; VP's
 *         Dolby Vision tunnel setting then decides, as for a capture card.
 *   An 8-bit source may ride a 10-bit encoding shifted up exactly, declared
 *   bit_depth 8. Nothing else is converted.
 *
 * Reserved fields must be zero.
 */

#ifndef VP_SOURCE_PLUGIN_H
#define VP_SOURCE_PLUGIN_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VP_SOURCE_PLUGIN_ABI_VERSION        7u
#define VP_SOURCE_PLUGIN_ABI_VERSION_OLDEST 7u   /* oldest VP still loads */

#if defined(_WIN32)
#define VP_SOURCE_PLUGIN_EXPORT __declspec(dllexport)
#else
#define VP_SOURCE_PLUGIN_EXPORT __attribute__((visibility("default")))
#endif

/* Results. Every function that can fail returns one; negative is failure. */
#define VP_SOURCE_OK                0
#define VP_SOURCE_ERROR            -1   /* details went to host->log */
#define VP_SOURCE_ERROR_ARGUMENT   -2
#define VP_SOURCE_ERROR_STATE      -3   /* e.g. wait_frame before start */
#define VP_SOURCE_ERROR_UNSUPPORTED -4
#define VP_SOURCE_ERROR_TIMEOUT     -5  /* a host call's wait ran out;
                                           nothing was done */

/* wait_frame outcomes (non-negative). */
#define VP_SOURCE_WAIT_FRAME          0   /* *frame filled; release it later */
#define VP_SOURCE_WAIT_STATE_CHANGED  1   /* call get_state before the next
                                             wait; no frame was returned */
#define VP_SOURCE_WAIT_TIMEOUT        2
#define VP_SOURCE_WAIT_STOPPED        3   /* stop was called; return now */

/* Frame encodings a plugin may declare. Only plugins use these: VP's
 * capture cards never deliver them. */
#define VP_SOURCE_ENCODING_NONE   0u
#define VP_SOURCE_ENCODING_P010   1u
#define VP_SOURCE_ENCODING_BGRA8  3u
#define VP_SOURCE_ENCODING_R10L   4u

/* Transfer functions and colour spaces: the interface's own numbers, mapped
 * to VP's enums by name, so VP may reorder its enums. */
#define VP_SOURCE_EOTF_UNKNOWN    0u
#define VP_SOURCE_EOTF_SDR        1u
#define VP_SOURCE_EOTF_PQ         2u
#define VP_SOURCE_EOTF_HLG        3u

#define VP_SOURCE_COLORSPACE_UNKNOWN     0u
#define VP_SOURCE_COLORSPACE_REC_601_525 1u
#define VP_SOURCE_COLORSPACE_REC_601_625 2u
#define VP_SOURCE_COLORSPACE_REC_709     3u
#define VP_SOURCE_COLORSPACE_BT_2020     4u

#define VP_SOURCE_FRAME_DISCONTINUITY   (1u << 0)   /* first frame after a
                                                       seek, file change or
                                                       format change */

/* vp_source_state.flags */
#define VP_SOURCE_STATE_EXACT_SIGNAL    (1u << 0)   /* the plugin generates
                                                       this signal exactly: VP takes it as
                                                       declared, no LLDV or Dolby Vision tunnel */
#define VP_SOURCE_STATE_RAW_OUTPUT      (1u << 1)   /* with EXACT_SIGNAL
                                                       only: the codes go out unprocessed, else
                                                       black (R10L, output size, limited range) */
#define VP_SOURCE_STATE_NATIVE_RASTER   (1u << 2)   /* show the frames
                                                       1:1: Screen and Zoom profiles set
                                                       aside while set; nothing is saved */

#define VP_SOURCE_LOG_ERROR   0u
#define VP_SOURCE_LOG_WARNING 1u
#define VP_SOURCE_LOG_INFO    2u
#define VP_SOURCE_LOG_DEBUG   3u

/* HDR10 static metadata, in VP's units: CIE 1931 xy chromaticities and
 * cd/m2. has_mastering covers primaries, white point and both mastering
 * luminances; has_light_level covers MaxCLL and MaxFALL. */
typedef struct vp_source_hdr10 {
    uint32_t has_mastering;
    uint32_t has_light_level;
    double   red_x, red_y;
    double   green_x, green_y;
    double   blue_x, blue_y;
    double   white_x, white_y;
    double   max_mastering_luminance;
    double   min_mastering_luminance;
    double   max_cll;
    double   max_fall;
} vp_source_hdr10;

/* The signal the input is delivering now: VP's VideoState and DisplayMode
 * in plain fields. valid == 0 means no signal; ignore the rest. */
typedef struct vp_source_state {
    uint32_t struct_size;       /* sizeof(vp_source_state), set by VP */
    uint32_t valid;
    uint32_t width;             /* pixels */
    uint32_t height;
    uint32_t time_scale;        /* ticks per second (DisplayMode) */
    uint32_t frame_duration;    /* ticks per frame, e.g. 1001 at 24000 */
    uint32_t encoding;
    uint32_t eotf;
    uint32_t colorspace;
    uint32_t bit_depth;         /* the source's bits per sample: 8 or 10 (P010
                                   and R10L only); 0 = the encoding's own
                                   depth */
    vp_source_hdr10    hdr10;
    uint32_t flags;             /* VP_SOURCE_STATE_*; filled only when
                                   struct_size covers it */
} vp_source_state;

/* One frame lent to VP. VP reads data until it calls release_frame with
 * the same handle; the plugin keeps the memory valid until then. */
typedef struct vp_source_frame {
    uint32_t    struct_size;    /* sizeof(vp_source_frame), set by VP before
                                   each wait_frame */
    uint32_t    flags;
    const void* data;           /* planes as described at the top */
    uint64_t    size;           /* bytes; must equal the state's frame size */
    uint64_t    counter;        /* monotonic; a gap means frames were missed */
    int64_t     timestamp;      /* plugin clock ticks: when this frame is
                                   due on screen */
    void*       handle;         /* opaque, for release_frame */
} vp_source_frame;

/* What host->wait_presented saw: a frame handed to the display. */
typedef struct vp_source_presented {
    uint32_t struct_size;       /* set by the plugin */
    uint32_t dxgi_stats;        /* 1: the DXGI fields below are valid */
    uint64_t source_frame;      /* the frame counter presented (at least the
                                   one asked for) */
    uint64_t vp_present;        /* VP's present count */
    int64_t  submit_qpc;        /* QueryPerformanceCounter at Present */
    uint32_t dxgi_present_id;   /* DXGI's present count after Present */
    uint32_t dxgi_shown_id;     /* DXGI's last present on the screen then */
    int64_t  dxgi_shown_qpc;    /* and when it went on the screen */
} vp_source_presented;

/* Services VP offers the plugin. Valid from create until destroy returns.
 * Those after log exist if struct_size covers them; VP_SOURCE_ERROR_UNSUPPORTED: VP cannot. */
typedef struct vp_source_host {
    uint32_t abi_version;       /* the version this plugin answered */
    uint32_t struct_size;       /* sizeof(vp_source_host), set by VP */
    void*    context;           /* pass back unchanged */
    const char* plugin_dir;     /* UTF-8; the folder holding the plugin DLL */
    void (*log)(void* context, uint32_t level, const char* message_utf8);

    /* Waits until VP has presented a frame of this input whose
     * counter is source_frame or later, presented after this call began, into *out. */
    int32_t (*wait_presented)(void* context, uint64_t source_frame,
                              uint32_t timeout_ms, vp_source_presented* out);
} vp_source_host;

typedef struct vp_source_instance vp_source_instance;

/* The plugin's function table. Static storage in the plugin. */
typedef struct vp_source_plugin_api {
    uint32_t abi_version;
    uint32_t struct_size;
    const char* name;           /* UTF-8, unique: VP's device list shows it */
    const char* section;        /* unique cfg section, [a-z0-9_] only: VP sends
                                   its keys at each start and finds the plugin
                                   by it */
    const char* input_name;     /* UTF-8; the name of its one input in VP's
                                   input list */

    int32_t (*create)(const vp_source_host* host, vp_source_instance** out);
    void    (*destroy)(vp_source_instance* inst);   /* any thread, after
                                                       every frame is
                                                       released */

    int32_t (*start)(vp_source_instance* inst);
    int32_t (*stop)(vp_source_instance* inst);      /* wakes wait_frame */

    int32_t (*get_state)(vp_source_instance* inst, vp_source_state* out);

    /* Waits up to timeout_ms. Returns VP_SOURCE_WAIT_* or a negative
     * result. The first call after start returns STATE_CHANGED. */
    int32_t (*wait_frame)(vp_source_instance* inst, uint32_t timeout_ms,
                          vp_source_frame* out);
    void    (*release_frame)(vp_source_instance* inst, void* handle);

    int64_t (*clock_now)(vp_source_instance* inst);
    int64_t (*clock_ticks_per_second)(vp_source_instance* inst);

    uint64_t (*frames_captured)(vp_source_instance* inst);
    uint64_t (*frames_missed)(vp_source_instance* inst);

    /* One UTF-8 command line; VP_SOURCE_ERROR_UNSUPPORTED if unknown. Before
     * each start VP sends "settings " and the section's key=value entries,
     * split by 0x1f, indexed keys (folder.1, ...) repeated in order, then
     * idle_format, the fullscreen display's mode as "<w>x<h>@<num>/<den>
     * sdr|pq" when VP can read it. */
    int32_t (*send_command)(vp_source_instance* inst,
                            const char* command_utf8);
} vp_source_plugin_api;

/* The one exported symbol. Returns NULL if the plugin cannot run with
 * this host (it may log why). */
typedef const vp_source_plugin_api* (*vp_source_plugin_get_api_fn)(
    uint32_t host_abi_version);

#define VP_SOURCE_PLUGIN_ENTRY_NAME "vp_source_plugin_get_api"

#ifdef __cplusplus
}
#endif

#endif
