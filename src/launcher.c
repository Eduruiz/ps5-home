// The PS5 Home tile in the Media tab: an app with no executable, a
// param.json of the Media category (applicationCategoryType 65536) whose
// deeplinkUri the console opens in its own browser, and an icon. Registered
// through sceAppInstUtil, as ps5-web-file-manager (owendswang) and
// PS5-Download-Manager (jpemendonca) do.
//
// Installed at every start, except once the user deleted it from the home
// screen: then it stays away until the page puts it back.

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "launcher.h"
#include "util.h"

// Both outside the tile's folder, which deleting the tile takes away.
// Written once the tile is registered by us:
static char g_marker_path[600];
// Written once the tile was found deleted on the console:
static char g_deleted_path[600];
static int g_port;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;  // one change at a time

static int file_exists(const char *path) {
  struct stat st;
  return stat(path, &st) == 0;
}

static void set_flag(const char *path, int on) {
  if (!on) {
    unlink(path);
    return;
  }
  FILE *f = fopen(path, "w");
  if (f) fclose(f);
}

#ifdef __PROSPERO__
#include <dlfcn.h>
#include <ps5/kernel.h>

#include "launcher_icon.h"

#define TITLE_ID "PSHM00001"
#define APP_DIR "/user/app/" TITLE_ID

int sceAppInstUtilInitialize(void);
int sceAppInstUtilAppInstallAll(void *);

// Writes path only when its content differs; *changed is set when it did,
// *existed tells whether there was a file before.
static int write_if_changed(const char *path, const void *data, size_t len, int *changed, int *existed) {
  static char old[256 * 1024];
  FILE *f = fopen(path, "rb");
  if (existed) *existed = f != NULL;
  if (f) {
    size_t n = fread(old, 1, sizeof(old), f);
    fclose(f);
    if (n == len && !memcmp(old, data, len)) return 0;
  }
  f = fopen(path, "wb");
  if (!f) return -1;
  int ok = fwrite(data, 1, len, f) == len;
  if (fclose(f)) ok = 0;
  if (ok) *changed = 1;
  return ok ? 0 : -1;
}

static int init_util(void) {
  static int done;
  if (done) return 0;
  int err = sceAppInstUtilInitialize();
  log_step("launcher: initialized (0x%08x)", (unsigned)err);
  if (!err) done = 1;
  return err;
}

// An installed tile keeps the link it was installed with: a new param.json
// (another port) is taken only after an uninstall.
static void unregister_app(void) {
  uint32_t handle;
  int (*uninstall)(const char *) = NULL;
  if (!kernel_dynlib_handle(-1, "libSceAppInstUtil.sprx", &handle))
    uninstall = (int (*)(const char *))kernel_dynlib_resolve(-1, handle, "Sx4TTyrQccE");
  if (uninstall) log_step("launcher: tile removed (0x%08x)", (unsigned)uninstall(TITLE_ID));
}

static int register_app(void) {
  uint32_t handle;
  int (*install_title_dir)(const char *, const char *, void *) = NULL;
  if (!kernel_dynlib_handle(-1, "libSceAppInstUtil.sprx", &handle))
    install_title_dir = (void *)kernel_dynlib_resolve(-1, handle, "Wudg3Xe3heE");
  if (install_title_dir) return install_title_dir(TITLE_ID, "/user/app/", NULL);
  return sceAppInstUtilAppInstallAll(NULL);
}

// Whether the console still lists the tile: its folder and, when the system
// answers, its entry. A tile deleted from the home screen loses both.
static int tile_present(void) {
  if (!file_exists(APP_DIR "/sce_sys/param.json")) return 0;
  // Looked up by name: a missing symbol must not keep the payload from loading
  int (*app_exists)(const char *, int *) =
      (int (*)(const char *, int *))dlsym(RTLD_DEFAULT, "sceAppInstUtilAppExists");
  if (!app_exists) return 1;
  int exists = 1;
  int err = app_exists(TITLE_ID, &exists);
  log_step("launcher: tile listed by the system: %d (0x%08x)", exists, (unsigned)err);
  return err || exists;
}

static int install_tile(void) {
  char link[64];
  if (g_port == 80) snprintf(link, sizeof(link), "http://127.0.0.1/");
  else snprintf(link, sizeof(link), "http://127.0.0.1:%d/", g_port);
  char param[512];
  int len = snprintf(param, sizeof(param),
                     "{\n"
                     "  \"applicationCategoryType\": 65536,\n"
                     "  \"titleId\": \"%s\",\n"
                     "  \"deeplinkUri\": \"%s\",\n"
                     "  \"localizedParameters\": {\n"
                     "    \"defaultLanguage\": \"en-US\",\n"
                     "    \"en-US\": { \"titleName\": \"PS5 Home\" }\n"
                     "  }\n"
                     "}\n",
                     TITLE_ID, link);
  if (mkdir_p(APP_DIR "/sce_sys")) {
    log_step("launcher: cannot create %s: %s", APP_DIR, strerror(errno));
    return -1;
  }
  int changed = 0, param_changed = 0, param_existed = 0;
  if (write_if_changed(APP_DIR "/sce_sys/param.json", param, (size_t)len, &param_changed, &param_existed) ||
      write_if_changed(APP_DIR "/sce_sys/icon0.png", launcher_icon, launcher_icon_len, &changed, NULL)) {
    log_step("launcher: cannot write the tile: %s", strerror(errno));
    return -1;
  }
  if (param_changed && param_existed) unregister_app();
  int err = register_app();
  if (err) {
    log_step("launcher: registering the tile failed (0x%08x)", (unsigned)err);
    return -1;
  }
  set_flag(g_marker_path, 1);
  log_step("launcher: tile %s (opens %s)", changed || param_changed ? "installed" : "checked", link);
  return 0;
}

// At start: put the tile in, unless the user deleted it on the console.
static void start(void) {
  if (file_exists(g_deleted_path)) {
    log_step("launcher: tile deleted on the console, left out");
    return;
  }
  if (init_util()) return;
  // Registered by us before and gone now: the user deleted it
  if (file_exists(g_marker_path) && !tile_present()) {
    log_step("launcher: tile deleted on the console, left out");
    set_flag(g_deleted_path, 1);
    set_flag(g_marker_path, 0);
    return;
  }
  install_tile();
}

static void restore(void) {
  if (init_util()) return;
  install_tile();
}

#else

// The PC build has no tile: the flags alone, to try the page.
static void start(void) {
  log_step("launcher: tile %s (PC build: nothing to do)", file_exists(g_deleted_path) ? "deleted" : "on");
}

static void restore(void) {
  log_step("launcher: tile restored (PC build: nothing to do)");
}

#endif

void launcher_init(const char *data_dir, int port) {
  snprintf(g_marker_path, sizeof(g_marker_path), "%s/tile-registered", data_dir);
  snprintf(g_deleted_path, sizeof(g_deleted_path), "%s/tile-deleted", data_dir);
  g_port = port;
}

void launcher_start(void) {
  pthread_mutex_lock(&g_lock);
  start();
  pthread_mutex_unlock(&g_lock);
}

int launcher_deleted(void) {
  return file_exists(g_deleted_path);
}

static void *restore_thread(void *arg) {
  (void)arg;
  pthread_mutex_lock(&g_lock);
  restore();
  pthread_mutex_unlock(&g_lock);
  return NULL;
}

void launcher_restore(void) {
  pthread_mutex_lock(&g_lock);
  set_flag(g_deleted_path, 0);
  pthread_mutex_unlock(&g_lock);
  spawn_thread(restore_thread, NULL);
}
