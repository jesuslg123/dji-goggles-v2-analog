/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * DJI's own screen while the analog view is open: only the battery of the
 * goggles stays. Its other icons, its warnings and its menus come back when
 * the view is left. What we have to say is in our strip.
 *
 * DJI's interface (libtp1801_gui.so) runs in this same process. Each icon is
 * a window with a name, from racing_chnl_osd_win.xml. The functions at the
 * end have the names of DJI's, so the loader takes ours first: they call
 * DJI's and add what we need.
 *
 * DJI's state is left alone: windows are made transparent, not hidden, so
 * DJI goes on showing and hiding them, and only the opacity has to be put
 * back. Nothing is written in DJI's files.
 */
#ifndef DJI_OSD_H
#define DJI_OSD_H

#include <dlfcn.h>
#include <string.h>

static void logf_(const char *fmt, ...);

/* Parts of the screen of the digital video. Its battery, racing_gs_voltage_win, is not in the list. */
static const char *const osd_parts[] = {
    "racing_fc_osd_win", "racing_kbps_osd_win", "racing_delay_osd_win", "gnd_sd_win", "gnd_rec_win", "uav_sd_win", "uav_rec_win",
    "racing_player_win", "racing_audience_win", "racing_rc_signal_win", "custom_osd_win", "sd_prompt_osd_win",
};
#define OSD_PARTS (sizeof(osd_parts) / sizeof(osd_parts[0]))

static struct {
    void *root, *part[OSD_PARTS];
    void *warning[3];
    void *menu;       /* DJI's top menu: not a window, it has one */
    void *menu_win;   /* made transparent, to be put back */
    int on;           /* as it is now on the screen */
} g_osd;

/* std::string of the STLport that DJI uses [C, libtp1801_gui.so setShowInfo: the text is at the last word] */
typedef struct {
    char room[16];
    const char *end, *start;
} osd_string_t;

/* DJI's own function. Not with RTLD_NEXT: with this Android's loader that finds ours again [C, simulator]. */
static void *osd_dji(const char *lib, const char *name)
{
    void *h = dlopen(lib, RTLD_NOW), *p = h ? dlsym(h, name) : NULL;
    if (!p)
        logf_("dji_osd: no %s", name);
    return p;
}
#define OSD_MMS "/system/lib/libmmscore.so"
#define OSD_GUI "/system/lib/libtp1801_gui.so"
#define OSD_REAL(fn, type, lib, name) \
    static __typeof__(type) fn; \
    if (!fn) \
        fn = (__typeof__(type))osd_dji(lib, name)

/*
 * A window has the opacity that it gets when it is shown, and the one it is
 * drawn with: 0 while DJI hides it. setOpacity() sets both, so a hidden part
 * of a screen gets its 0 back.
 */
static void osd_opacity(void *win, void *root, unsigned value)
{
    OSD_REAL(set, void (*)(void *, unsigned, int), OSD_MMS, "_ZN9MMSWindow10setOpacityEjb");
    OSD_REAL(draw, int (*)(void *, void *, unsigned, int), OSD_MMS, "_ZN9MMSWindow21setChildWindowOpacityEPS_hb");
    OSD_REAL(shown, int (*)(void *, int, int), OSD_MMS, "_ZN9MMSWindow7isShownEbb");
    if (!win || !set || !draw || !shown)
        return;
    int there = shown(win, 0, 0) & 0xff;
    set(win, value, there);
    if (!there && root)
        draw(root, win, 0, 0);
}

static int osd_news(void)
{
    return g_analog_active != g_osd.on;
}

static void osd_apply(void)
{
    OSD_REAL(window_of, void *(*)(void *), OSD_GUI, "_ZN9GlassMenu15getParentWindowEv");
    int on = g_analog_active;
    unsigned value = on ? 0 : 255;
    for (unsigned k = 0; k < OSD_PARTS; k++)
        osd_opacity(g_osd.part[k], g_osd.root, value);
    for (unsigned k = 0; k < 3; k++)
        osd_opacity(g_osd.warning[k], NULL, value);
    if (on)
        g_osd.menu_win = g_osd.menu && window_of ? window_of(g_osd.menu) : NULL;
    osd_opacity(g_osd.menu_win, NULL, value);
    g_osd.on = on;
    logf_("dji_osd: DJI's icons and menus %s", on ? "off" : "back");
}

/*
 * Ours, in front of DJI's. Only functions that throw nothing: an exception of
 * DJI's that has to go through this C code ends the whole interface, as it
 * did with MMSDialogManager::loadDialog() [C, simulator].
 */
#define OSD_OURS __attribute__((visibility("default")))

/* MMSWindow::findWindow(std::string): DJI looks up its parts once, when it makes the screen. */
OSD_OURS void *_ZN9MMSWindow10findWindowESs(void *root, void *name)
{
    OSD_REAL(find, void *(*)(void *, void *), OSD_MMS, "_ZN9MMSWindow10findWindowESs");
    void *win = find ? find(root, name) : NULL;
    if (win && !strcmp(((const osd_string_t *)name)->start, osd_parts[0])) { /* no other screen has this one */
        g_osd.root = root;
        g_osd.on = 0;
        for (unsigned k = 0; k < OSD_PARTS; k++) {
            osd_string_t s = {.start = osd_parts[k], .end = osd_parts[k] + strlen(osd_parts[k])};
            g_osd.part[k] = find(root, &s);
            if (!g_osd.part[k])
                logf_("dji_osd: no window %s", osd_parts[k]);
        }
    }
    return win;
}

/* GlassErrorPopupRefreshTask(MMSPopupWindow *normal, *green, *red, MMSTextBoxWidget *, *, *): gets the windows of the warnings. */
OSD_OURS void *_ZN26GlassErrorPopupRefreshTaskC1EP14MMSPopupWindowS1_S1_P16MMSTextBoxWidgetS3_S3_(
    void *task, void *normal, void *green, void *red, void *a, void *b, void *c)
{
    OSD_REAL(make, void *(*)(void *, void *, void *, void *, void *, void *, void *), OSD_GUI,
             "_ZN26GlassErrorPopupRefreshTaskC1EP14MMSPopupWindowS1_S1_P16MMSTextBoxWidgetS3_S3_");
    g_osd.warning[0] = normal;
    g_osd.warning[1] = green;
    g_osd.warning[2] = red;
    return make ? make(task, normal, green, red, a, b, c) : task;
}

/* GlassRacingTopMenu::updateParamImpl(): called again and again while DJI's menu is open, which is where Analog is chosen. */
OSD_OURS int _ZN18GlassRacingTopMenu15updateParamImplEv(void *menu)
{
    OSD_REAL(update, int (*)(void *), OSD_GUI, "_ZN18GlassRacingTopMenu15updateParamImplEv");
    g_osd.menu = menu;
    return update ? update(menu) : 0;
}

/* GlassRacingChnlUI::updateParam(): DJI's own loop, in a thread beside the interface's, asks it if anything is new. */
OSD_OURS int _ZN17GlassRacingChnlUI11updateParamEv(void *ui)
{
    OSD_REAL(update, int (*)(void *), OSD_GUI, "_ZN17GlassRacingChnlUI11updateParamEv");
    int news = update ? update(ui) & 0xff : 0;
    return news || osd_news();
}

/* GlassRacingChnlUI::onProgressUpdate(): what follows if so, in the thread of the interface. */
OSD_OURS void _ZN17GlassRacingChnlUI16onProgressUpdateEv(void *ui)
{
    OSD_REAL(progress, void (*)(void *), OSD_GUI, "_ZN17GlassRacingChnlUI16onProgressUpdateEv");
    if (progress)
        progress(ui);
    if (osd_news())
        osd_apply();
}

#endif
